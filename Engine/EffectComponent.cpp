#include "EffectComponent.h"
#include <algorithm>
#include <cmath>
#include "GameObject.h"
#include "ObjectManager.h"
#include "RenderManager.h"
#include "InstanceManager.h"
#include "ResourceManager.h"
#include "IOManager.h"
#include "Texture.h"
#include "Model.h"
#include "Mesh.h"
#include "DefaultMaterial.h"
#include <cstring>
#include "TimeManager.h"
#include "iRender.h"
#include "iPhysics.h"
#include "Logger.h"
#include "MathFunctions.h"
#ifdef EDITOR
#include "Editor.h"
#endif

using namespace Fx;

namespace
{
	constexpr float Pi = 3.14159265f;
	// Steps longer than this are split, a frame hitch must not throw particles through walls or past their forces
	constexpr float MaxStep = 1.0f / 30.0f;
	constexpr int MaxParticleLimit = 200000;
	constexpr float MaxJump = 50.0f; // meters in one step: a teleport, not movement (a bullet tracer moves 3 m a frame at 30 FPS)

	// Row-vector matrices: point * matrix
	Math::Vector3 TransformPoint(const Math::Matrix& m, const Math::Vector3& p)
	{
		return Math::Vector3(
			p.x * m.data[0][0] + p.y * m.data[1][0] + p.z * m.data[2][0] + m.data[3][0],
			p.x * m.data[0][1] + p.y * m.data[1][1] + p.z * m.data[2][1] + m.data[3][1],
			p.x * m.data[0][2] + p.y * m.data[1][2] + p.z * m.data[2][2] + m.data[3][2]);
	}

	Math::Vector3 TransformDirection(const Math::Matrix& m, const Math::Vector3& d)
	{
		return Math::Vector3(
			d.x * m.data[0][0] + d.y * m.data[1][0] + d.z * m.data[2][0],
			d.x * m.data[0][1] + d.y * m.data[1][1] + d.z * m.data[2][1],
			d.x * m.data[0][2] + d.y * m.data[1][2] + d.z * m.data[2][2]);
	}

	Math::Vector3 SafeNormal(const Math::Vector3& v, const Math::Vector3& fallback)
	{
		const float length = v.Length();
		return length > 1e-6f ? v / length : fallback;
	}

	// A direction turned by the object's rotation, its scale doesn't stretch it
	Math::Vector3 RotateOnly(const Math::Matrix& m, const Math::Vector3& v)
	{
		const float length = v.Length();
		return length > 0.0f ? SafeNormal(TransformDirection(m, v), v) * length : v;
	}

	Math::Vector3 V3(const Math::Vector4& v) { return Math::Vector3(v.x, v.y, v.z); }

	// A divergence free swirl (no component depends on its own axis): it stirs without gathering or thinning out
	Math::Vector3 CurlAt(const Math::Vector3& p, float time, float scale)
	{
		const float k = 1.0f / std::max(scale, 0.01f);
		return Math::Vector3(
			std::sin(p.y * k + time * 0.7f) + std::sin(p.z * k * 1.31f + time * 1.13f),
			std::sin(p.z * k + time * 0.91f) + std::sin(p.x * k * 1.73f + time * 0.61f),
			std::sin(p.x * k + time * 1.27f) + std::sin(p.y * k * 1.17f + time * 0.83f)) * 0.5f;
	}

	// Every value of every particle draws its own random numbers: the slot tells them apart
	uint32_t Slot(int emitter, int module, int param)
	{
		return static_cast<uint32_t>((emitter + 1) * 4096 + (module + 1) * 64 + param * 2);
	}
	constexpr int PropertiesModule = 62;

	float Uniform01(uint32_t seed, uint32_t slot) { return Hash01(seed, slot); }

	Math::Vector3 RandomDirection(uint32_t seed, uint32_t slot)
	{
		const float z = Uniform01(seed, slot) * 2.0f - 1.0f;
		const float a = Uniform01(seed, slot + 1) * 2.0f * Pi;
		const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
		return Math::Vector3(r * std::cos(a), z, r * std::sin(a));
	}

	// Rotates v about a unit axis
	Math::Vector3 Rotate(const Math::Vector3& v, const Math::Vector3& axis, float angle)
	{
		const float c = std::cos(angle), s = std::sin(angle);
		return v * c + axis.Cross(v) * s + axis * (axis.Dot(v) * (1.0f - c));
	}
}

EffectComponent::EffectComponent(GameObject* owner)
	: Component(owner)
{
	// Copies of a prefab don't puff in step
	static uint32_t counter = 0;
	m_seedCounter ^= (++counter) * 0x85EBCA6Bu;
}

EffectComponent::EffectComponent(GameObject* owner, EffectComponent* other)
	: EffectComponent(owner)
{
	m_effectName = other->m_effectName;
	m_asset = other->m_asset;
	m_overrides = other->m_overrides;
	m_playOnStart = other->m_playOnStart;
	m_previewInEditor = other->m_previewInEditor;
	m_autoDestroy = other->m_autoDestroy;
}

uint32_t EffectComponent::NextSeed()
{
	m_seedCounter = m_seedCounter * 1664525u + 1013904223u;
	return m_seedCounter ^ (m_seedCounter >> 13);
}

void EffectComponent::SetEffect(const std::string& name)
{
	m_effectName = name;
	m_asset = name.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<EffectAsset>(name, true);
	if (!name.empty() && !m_asset)
	{
		Logger::Warning("Effect {} not found", name);
	}
	m_assetVersion = 0;
	Rebuild();
}

void EffectComponent::Rebuild()
{
	const bool wasPlaying = IsPlaying();
	m_emitters.clear();
	m_parameters.clear();
	if (!m_asset)
	{
		return;
	}
	m_assetVersion = m_asset->GetVersion();
	for (const UserParameter& p : m_asset->Parameters)
	{
		m_parameters[p.Name] = p.Default;
	}
	for (const auto& [name, value] : m_overrides)
	{
		m_parameters[name] = value;
	}
	for (size_t i = 0; i < m_asset->Emitters.size(); i++)
	{
		EmitterState state;
		state.Index = static_cast<int>(i);
		state.Enabled = m_asset->Emitters[i].Enabled;
		state.BurstDone.assign(m_asset->Emitters[i].Modules.size(), false);
		state.Batches.resize(m_asset->Emitters[i].Renderers.size());
		state.BatchTextures.resize(m_asset->Emitters[i].Renderers.size());
		m_emitters.push_back(std::move(state));
	}
	if (wasPlaying)
	{
		Play();
	}
}

Context EffectComponent::EmitterContext(const EmitterState& state) const
{
	Context context;
	context.EmitterAge = state.Duration > 0.0f ? std::clamp((state.Time - state.Delay) / state.Duration, 0.0f, 1.0f) : 0.0f;
	context.EffectTime = m_lifeTime;
	context.Seed = state.LoopSeed;
	context.Parameters = &m_parameters;
	return context;
}

void EffectComponent::StartLoop(EmitterState& state, bool first)
{
	const Emitter& emitter = m_asset->Emitters[state.Index];
	state.LoopSeed = NextSeed();
	Context context;
	context.EffectTime = m_lifeTime;
	context.Seed = state.LoopSeed;
	context.Parameters = &m_parameters;
	const Module& p = emitter.Properties;
	state.Duration = std::max(Evaluate(p.V(P::Duration), context, Slot(state.Index, PropertiesModule, P::Duration)).x, 0.01f);
	state.Delay = (first || !p.Flag(P::DelayFirstLoopOnly)) ? std::max(Evaluate(p.V(P::Delay), context, Slot(state.Index, PropertiesModule, P::Delay)).x, 0.0f) : 0.0f;
	state.Time = 0.0f;
	std::fill(state.BurstDone.begin(), state.BurstDone.end(), false);
}

// ---------------------------------------------------------------------- playback
void EffectComponent::Start()
{
	m_simulationStarted = true;
	m_initialOverrides = m_overrides;
	if (m_asset && m_asset->GetVersion() != m_assetVersion)
	{
		Rebuild();
	}
	Clear();
	m_hasLastPosition = false;
	m_hasPlayed = false;
	for (EmitterState& state : m_emitters)
	{
		state.Playing = false;
	}
	if (m_playOnStart)
	{
		Play();
	}
}

void EffectComponent::Reset()
{
	if (m_simulationStarted)
	{
		m_overrides = m_initialOverrides;
		Rebuild();
	}
	m_simulationStarted = false;
	m_hasPlayed = false;
	m_stopAfterStep = false;
	Clear();
	for (EmitterState& state : m_emitters)
	{
		state.Playing = false;
	}
	m_previewRestart = 1.0f;
}

void EffectComponent::Play()
{
	if (!m_asset)
	{
		return;
	}
	if (m_asset->GetVersion() != m_assetVersion)
	{
		Rebuild();
	}
	m_hasPlayed = true;
	m_lifeTime = 0.0f;
	m_stopAfterStep = false;
	// A fresh start (spawned, play start) begins its trail where the object is now. Recorded at the first step instead,
	// a tracer spawned at the muzzle and moved with its bullet before that step started a frame's flight (1.5 - 3 m at
	// 100 m/s) in front of the muzzle. A running effect played again keeps its last position: a muzzle flash on a moving
	// weapon still inherits the weapon's velocity
	if (!m_hasLastPosition)
	{
		m_lastPosition = m_owner->GetWorldMatrix().GetPosition();
		m_hasLastPosition = true;
	}
	for (EmitterState& state : m_emitters)
	{
		state.Playing = state.Enabled;
		state.Loop = 0;
		state.SpawnCarry = 0.0f;
		state.DistanceCarry = 0.0f;
		state.TrailStarted = false;
		StartLoop(state, true);
	}
	// Prewarm: looping emitters run a while in coarse steps, they look like they have always been running
	float prewarm = 0.0f;
	for (const EmitterState& state : m_emitters)
	{
		const Emitter& emitter = m_asset->Emitters[state.Index];
		if (state.Playing && emitter.Properties.Flag(P::Prewarm) && emitter.Properties.Option(P::Loops) == 0)
		{
			prewarm = std::max(prewarm, std::min(state.Duration * 2.0f + 2.0f, 30.0f));
		}
	}
	if (prewarm > 0.0f)
	{
		const int steps = static_cast<int>(std::ceil(prewarm / MaxStep));
		for (int i = 0; i < steps; i++)
		{
			Step(MaxStep);
		}
	}
}

void EffectComponent::Stop()
{
	// Moved since the last step (a tracer moved to the hit point and stopped in the same frame): the next step still
	// spawns along that last piece of the path, then stops. Stopped right away, trails ended a frame short of the wall
	if (m_hasLastPosition && (m_owner->GetWorldMatrix().GetPosition() - m_lastPosition).LengthSquared() > 1e-8f && IsPlaying())
	{
		m_stopAfterStep = true;
		return;
	}
	m_stopAfterStep = false;
	for (EmitterState& state : m_emitters)
	{
		state.Playing = false;
	}
}

void EffectComponent::Clear()
{
	for (EmitterState& state : m_emitters)
	{
		state.Particles.clear();
		for (ParticleRenderer::Batch& batch : state.Batches)
		{
			batch.Particles.clear();
		}
	}
}

void EffectComponent::Emit(int count)
{
	if (!m_asset)
	{
		return;
	}
	const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
	for (EmitterState& state : m_emitters)
	{
		if (state.Enabled)
		{
			Spawn(state, m_asset->Emitters[state.Index], std::max(count, 0), position, 0.0f);
		}
	}
}

bool EffectComponent::IsPlaying() const
{
	return std::any_of(m_emitters.begin(), m_emitters.end(), [](const EmitterState& s) { return s.Playing; });
}

bool EffectComponent::IsAlive() const
{
	return std::any_of(m_emitters.begin(), m_emitters.end(), [](const EmitterState& s) { return s.Playing || !s.Particles.empty(); });
}

int EffectComponent::GetParticleCount() const
{
	size_t count = 0;
	for (const EmitterState& state : m_emitters)
	{
		count += state.Particles.size();
	}
	return static_cast<int>(count);
}

float EffectComponent::GetTime() const
{
	return m_lifeTime;
}

int EffectComponent::GetEmitterParticleCount(int emitter) const
{
	for (const EmitterState& state : m_emitters)
	{
		if (state.Index == emitter)
		{
			return static_cast<int>(state.Particles.size());
		}
	}
	return 0;
}

void EffectComponent::PreviewSeek(float time)
{
	Clear();
	m_hasLastPosition = false;
	Play();
	float left = std::max(time, 0.0f);
	while (left > 1e-4f)
	{
		const float step = std::min(left, 0.25f);
		Simulate(step);
		left -= step;
	}
	m_previewRestart = 0.0f;
}

void EffectComponent::SetPreviewMotion(PreviewMotion motion, float radius, float speed, float height)
{
	if (motion != PreviewMotion::None && m_previewMotion == PreviewMotion::None)
	{
		m_previewCenter = m_owner->GetWorldMatrix();
	}
	else if (motion == PreviewMotion::None && m_previewMotion != PreviewMotion::None)
	{
		m_owner->SetWorldMatrix(m_previewCenter);
	}
	if (motion != m_previewMotion || height != m_previewMotionHeight)
	{
		// A new path starts somewhere else: no trail along the jump
		m_hasLastPosition = false;
	}
	m_previewMotion = motion;
	m_previewMotionRadius = std::max(radius, 0.05f);
	m_previewMotionSpeed = std::max(speed, 0.0f);
	m_previewMotionHeight = height;
}

float EffectComponent::GetRibbonLifetime() const
{
	float longest = 0.0f;
	if (!m_asset)
	{
		return longest;
	}
	for (const Fx::Emitter& emitter : m_asset->Emitters)
	{
		if (!emitter.Enabled || std::none_of(emitter.Renderers.begin(), emitter.Renderers.end(), [](const Fx::Module& r) { return r.Type == ModuleType::RibbonRenderer; }))
		{
			continue;
		}
		float lifetime = 1.0f;	// a particle's default without a Lifetime module
		for (const Fx::Module& module : emitter.Modules)
		{
			if (module.Enabled && module.Type == ModuleType::Lifetime)
			{
				const Fx::Value& value = module.V(P::LifetimeValue);
				lifetime = value.ValueMode == Fx::Mode::Constant ? value.A.x : value.ValueMode == Fx::Mode::Random ? std::max(value.A.x, value.B.x) : 1.0f;
			}
		}
		longest = std::max(longest, std::max(lifetime, 0.001f));
	}
	return longest;
}

void EffectComponent::ApplyPreviewMotion(float time)
{
	if (time < m_previewMotionTime)
	{
		// Restarted (Play resets the time): the object jumps back to the path's start
		m_hasLastPosition = false;
	}
	m_previewMotionTime = time;
	const float r = m_previewMotionRadius;
	const float a = time * m_previewMotionSpeed / r;
	Math::Vector3 offset(0.0f, 0.0f, 0.0f);
	const float h = m_previewMotionHeight;
	switch (m_previewMotion)
	{
	case PreviewMotion::Circle: offset = Math::Vector3(std::cos(a) * r, h, std::sin(a) * r); break;
	case PreviewMotion::FigureEight: offset = Math::Vector3(std::sin(a) * r, h, std::sin(2.0f * a) * r * 0.5f); break;
	case PreviewMotion::Line: offset = Math::Vector3(std::sin(a) * r, h, 0.0f); break;
	case PreviewMotion::Vertical: offset = Math::Vector3(std::cos(a) * r, h + r + std::sin(a) * r, 0.0f); break;
	default: return;
	}
	Math::Matrix matrix = m_previewCenter;
	matrix.SetPosition(m_previewCenter.GetPosition() + offset);
	m_owner->SetWorldMatrix(matrix);
}

void EffectComponent::SetParameter(const std::string& name, const Math::Vector4& value)
{
	m_parameters[name] = value;
}

Math::Vector4 EffectComponent::GetParameter(const std::string& name) const
{
	auto it = m_parameters.find(name);
	return it != m_parameters.end() ? it->second : Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
}

void EffectComponent::SetEmitterEnabled(const std::string& name, bool enabled)
{
	if (!m_asset)
	{
		return;
	}
	for (EmitterState& state : m_emitters)
	{
		if (m_asset->Emitters[state.Index].Name == name)
		{
			state.Enabled = enabled;
			if (!enabled)
			{
				state.Playing = false;
			}
		}
	}
}

void EffectComponent::Update(float deltaTime)
{
	m_updatedThisFrame = true;
	Simulate(deltaTime);
	if (m_autoDestroy && m_hasPlayed && !IsAlive() && m_owner->ShouldDestroyOnReset())
	{
		ObjectManager::GetInstance()->QueueDestroy(m_owner);
	}
}

void EffectComponent::Render()
{
	if (m_asset && m_asset->GetVersion() != m_assetVersion)
	{
		// Edited in the effect editor: running emitters pick up the change
		Rebuild();
	}
#ifdef EDITOR
	// Outside play mode nothing calls Update: the editor previews the effect with the frame's time. One shot
	// emitters all play again together a second after the last of them finished
	if (!m_updatedThisFrame && !m_simulationStarted)
	{
		if (m_previewInEditor && m_asset)
		{
			const float deltaTime = m_previewPaused ? 0.0f : std::min(TimeManager::GetDeltaTime(), 0.1f) * std::max(m_previewSpeed, 0.0f);
			if (!IsAlive() && !m_previewPaused)
			{
				m_previewRestart += deltaTime;
				if (m_previewRestart >= 1.0f)
				{
					m_previewRestart = 0.0f;
					Play();
				}
			}
			Simulate(deltaTime);
		}
		else if (GetParticleCount() > 0 || IsPlaying())
		{
			Clear();
			Stop();
			m_previewRestart = 1.0f;
		}
	}
#endif
	m_updatedThisFrame = false;

	BuildBatches();
	InstanceManager* instances = RenderManager::GetInstance()->GetInstanceManager();
	for (EmitterState& state : m_emitters)
	{
		for (ParticleRenderer::Batch& batch : state.Batches)
		{
			if (!batch.Particles.empty())
			{
				instances->AddInstance(&batch);
			}
		}
	}
}

void EffectComponent::Simulate(float deltaTime)
{
	if (deltaTime <= 0.0f || !m_asset)
	{
		return;
	}
	if (m_asset->GetVersion() != m_assetVersion)
	{
		Rebuild();
	}
	deltaTime = std::min(deltaTime, 0.25f);
	const int steps = std::max(1, static_cast<int>(std::ceil(deltaTime / MaxStep)));
	for (int i = 0; i < steps; i++)
	{
		Step(deltaTime / static_cast<float>(steps));
	}
}

void EffectComponent::Step(float deltaTime)
{
	if (m_previewMotion != PreviewMotion::None && !m_simulationStarted)
	{
		// Moved per step, so the sub steps of a frame spread the movement like a moving object would
		ApplyPreviewMotion(m_lifeTime + deltaTime);
	}
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	const Math::Vector3 position = world.GetPosition();
	if (!m_hasLastPosition)
	{
		m_lastPosition = position;
		m_hasLastPosition = true;
	}
	// A jump (teleport, dragged in the editor) is not movement: no trail along it, no speed handed to particles
	if ((position - m_lastPosition).LengthSquared() > MaxJump * MaxJump)
	{
		m_lastPosition = position;
	}
	const Math::Vector3 moved = position - m_lastPosition;
	m_emitterVelocity = moved / deltaTime;
	m_lifeTime += deltaTime;
	m_stepCounter++;
	for (EmitterState& state : m_emitters)
	{
		StepEmitter(state, m_asset->Emitters[state.Index], deltaTime, position, moved);
	}
	SpawnFromEvents(deltaTime);
	for (EmitterState& state : m_emitters)
	{
		state.Spawned.clear();
		state.Died.clear();
		state.Collided.clear();
	}
	m_lastPosition = position;
	if (m_stopAfterStep)
	{
		// Stop() waited for this step to cover the path up to where the object was stopped
		m_stopAfterStep = false;
		for (EmitterState& state : m_emitters)
		{
			state.Playing = false;
		}
	}
}

void EffectComponent::StepEmitter(EmitterState& state, const Emitter& emitter, float deltaTime, const Math::Vector3& position, const Math::Vector3& moved)
{
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	const bool local = emitter.Properties.Flag(P::LocalSpace);
	const Math::Matrix toLocal = local ? world.GetInverse() : Math::Matrix();
	const Math::Vector3 camera = Render::GetCameraPosition();
	const bool collisionsAllowed = !local && m_simulationStarted;

	// ---- particles
	for (size_t i = 0; i < state.Particles.size();)
	{
		Particle& p = state.Particles[i];
		p.Age += deltaTime;
		if (p.Age >= p.Lifetime)
		{
			state.Died.push_back(Event{ WorldPosition(state, p), WorldVelocity(state, p), p.Seed });
			p = state.Particles.back();
			state.Particles.pop_back();
			continue;
		}
		Context c;
		c.ParticleAge = p.Age / p.Lifetime;
		c.EmitterAge = EmitterContext(state).EmitterAge;
		c.EffectTime = m_lifeTime;
		c.Speed = p.Velocity.Length();
		c.Size = p.Size.x;
		c.Seed = p.Seed;
		c.Parameters = &m_parameters;
		const Math::Vector3 worldPosition = local ? TransformPoint(world, p.Position) : p.Position;
		c.CameraDistance = (worldPosition - camera).Length();

		Math::Vector3 velocity = p.Velocity;
		Math::Vector3 stepVelocity;
		bool hasStepVelocity = false;
		bool killed = false;
		const Module* collision = nullptr;
		int collisionIndex = 0;
		for (size_t m = 0; m < emitter.Modules.size(); m++)
		{
			const Module& module = emitter.Modules[m];
			if (!module.Enabled)
			{
				continue;
			}
			const int mi = static_cast<int>(m);
			auto eval = [&](int param) { return Evaluate(module.V(param), c, Slot(state.Index, mi, param)); };
			switch (module.Type)
			{
			case ModuleType::Acceleration:
			{
				Math::Vector3 a = V3(eval(P::AccelerationValue));
				const bool worldSpace = module.Flag(P::AccelerationWorldSpace);
				// Into the particles' space
				if (worldSpace && local)
				{
					a = RotateOnly(toLocal, a);
				}
				else if (!worldSpace && !local)
				{
					a = RotateOnly(world, a);
				}
				Math::Vector3 gravity(0.0f, -9.81f * eval(P::Gravity).x, 0.0f);
				if (local)
				{
					gravity = RotateOnly(toLocal, gravity);
				}
				velocity += (a + gravity) * deltaTime;
				break;
			}
			case ModuleType::Drag:
				velocity *= std::clamp(1.0f - eval(P::DragValue).x * deltaTime, 0.0f, 1.0f);
				break;
			case ModuleType::CurlNoise:
			{
				const float strength = eval(P::NoiseStrength).x;
				const float pull = eval(P::NoisePull).x;
				const Math::Vector3 flow = CurlAt(p.Position, m_lifeTime * eval(P::NoiseSpeed).x, eval(P::NoiseScale).x);
				if (pull > 0.0f)
				{
					// Velocity pulled towards the field's flow (Unreal vector field tightness)
					const Math::Vector3 target = flow * strength;
					const float k = 1.0f - std::exp(-pull * deltaTime);
					velocity += (target - velocity) * k;
				}
				else
				{
					velocity += flow * (strength * deltaTime);
				}
				break;
			}
			case ModuleType::PointAttractor:
			{
				Math::Vector3 point = V3(eval(P::AttractorPosition));
				if (!local)
				{
					point = TransformPoint(world, point);
				}
				const Math::Vector3 to = point - p.Position;
				const float distance = to.Length();
				const float radius = std::max(eval(P::AttractorRadius).x, 1e-3f);
				if (distance > 1e-4f && distance < radius)
				{
					velocity += to / distance * (eval(P::AttractorStrength).x * (1.0f - distance / radius) * deltaTime);
				}
				break;
			}
			case ModuleType::VelocityOverLife:
			{
				const Math::Vector3 v = V3(eval(P::VelocityLife));
				const auto mode = static_cast<LifeMode>(module.Option(P::VelocityLifeMode));
				const Math::Vector3 base = hasStepVelocity ? stepVelocity : velocity;
				if (mode == LifeMode::Multiply)
				{
					stepVelocity = Math::Vector3(base.x * v.x, base.y * v.y, base.z * v.z);
				}
				else if (mode == LifeMode::Set)
				{
					stepVelocity = local ? v : RotateOnly(world, v);
				}
				else
				{
					stepVelocity = base + (local ? v : RotateOnly(world, v));
				}
				hasStepVelocity = true;
				break;
			}
			case ModuleType::Collision:
				collision = &module;
				collisionIndex = mi;
				break;
			default:
				break;
			}
		}
		p.Velocity = velocity;
		Math::Vector3 step = (hasStepVelocity ? stepVelocity : velocity) * deltaTime;
		if (collision && collisionsAllowed)
		{
			const float length = step.Length();
			if (length > 1e-5f)
			{
				const Math::Vector3 direction = step / length;
				const Physics::RaycastHit hit = Physics::RaycastIgnore(p.Position, direction, length, m_owner);
				if (hit.hasHit)
				{
					auto eval = [&](int param) { return Evaluate(collision->V(param), c, Slot(state.Index, collisionIndex, param)).x; };
					const auto response = static_cast<Response>(collision->Option(P::Response));
					p.Collisions++;
					state.Collided.push_back(Event{ hit.position, local ? RotateOnly(world, p.Velocity) : p.Velocity, p.Seed });
					const int maxCollisions = collision->Option(P::MaxCollisions);
					if (response == Response::Kill || (maxCollisions > 0 && p.Collisions >= maxCollisions && response != Response::Stop))
					{
						killed = true;
					}
					else
					{
						const Math::Vector3 normal = hit.normal;
						const float into = p.Velocity.Dot(normal);
						if (response == Response::Stop)
						{
							p.Velocity = Math::Vector3();
						}
						else if (into < 0.0f)
						{
							const float bounce = std::clamp(eval(P::Bounce), 0.0f, 1.0f);
							const Math::Vector3 normalPart = normal * into;
							const Math::Vector3 tangentPart = p.Velocity - normalPart;
							p.Velocity = tangentPart * (1.0f - std::clamp(eval(P::Friction), 0.0f, 1.0f)) - normalPart * bounce;
						}
						step = hit.position + normal * 0.01f - p.Position;
						p.Age += p.Lifetime * std::clamp(eval(P::LifeLoss), 0.0f, 1.0f);
					}
				}
			}
		}
		if (killed)
		{
			state.Died.push_back(Event{ WorldPosition(state, p), WorldVelocity(state, p), p.Seed });
			p = state.Particles.back();
			state.Particles.pop_back();
			continue;
		}
		p.Position += step;
		i++;
	}

	// ---- emission
	if (!state.Playing)
	{
		return;
	}
	const Module& props = emitter.Properties;
	state.Time += deltaTime;
	if (state.Time < state.Delay)
	{
		return;
	}
	const float loopTime = state.Time - state.Delay;
	Context context = EmitterContext(state);
	// The position the emitter had at the start of the step: new particles are spread along the path
	const Math::Vector3 fromPosition = position - moved;
	bool movingIgnoresRate = false;
	float perMeter = 0.0f;
	float rate = 0.0f;
	for (size_t m = 0; m < emitter.Modules.size(); m++)
	{
		const Module& module = emitter.Modules[m];
		if (!module.Enabled)
		{
			continue;
		}
		const int mi = static_cast<int>(m);
		auto eval = [&](int param) { return Evaluate(module.V(param), context, Slot(state.Index, mi, param)).x; };
		if (module.Type == ModuleType::SpawnRate)
		{
			rate += std::max(eval(P::Rate) * eval(P::RateScale), 0.0f);
		}
		else if (module.Type == ModuleType::SpawnBurst && !state.BurstDone[m])
		{
			const float at = eval(P::BurstTime);
			if (loopTime >= at)
			{
				state.BurstDone[m] = true;
				Spawn(state, emitter, static_cast<int>(std::round(std::max(eval(P::BurstCount), 0.0f))), position, 0.0f);
			}
		}
		else if (module.Type == ModuleType::SpawnPerUnit)
		{
			perMeter += std::max(eval(P::PerMeter), 0.0f);
			movingIgnoresRate = movingIgnoresRate || (module.Flag(P::IgnoreRateWhileMoving) && moved.LengthSquared() > 1e-8f);
		}
	}
	if (movingIgnoresRate)
	{
		rate = 0.0f;
	}
	// A trail (Spawn Per Meter) starts exactly where the emitter started moving and ends exactly where it was stopped.
	// The spread spawns of a step land at random places within their share of the path, so a tracer started up to
	// 1 / Per Meter after the muzzle and ended as far before the wall
	const bool trailMoves = perMeter > 0.0f && moved.LengthSquared() > 1e-8f;
	if (trailMoves && !state.TrailStarted)
	{
		Spawn(state, emitter, 1, fromPosition, 0.0f);
	}
	if (trailMoves)
	{
		state.TrailStarted = true;
	}
	state.SpawnCarry += rate * deltaTime;
	state.DistanceCarry += perMeter * moved.Length();
	const int count = static_cast<int>(state.SpawnCarry) + static_cast<int>(state.DistanceCarry);
	state.SpawnCarry -= std::floor(state.SpawnCarry);
	state.DistanceCarry -= std::floor(state.DistanceCarry);
	if (count > 0)
	{
		Spawn(state, emitter, count, fromPosition, deltaTime);
	}
	if (trailMoves && m_stopAfterStep)
	{
		// Spawned last, so it is the ribbon's head; fromPosition == position places it at the stop point
		Spawn(state, emitter, 1, position, 0.0f);
	}

	if (loopTime >= state.Duration)
	{
		const int loops = props.Option(P::Loops);
		state.Loop++;
		if (loops <= 0 || state.Loop < loops)
		{
			StartLoop(state, false);
		}
		else
		{
			state.Playing = false;
		}
	}
}

int EffectComponent::FindEmitter(const std::string& name) const
{
	for (size_t i = 0; i < m_emitters.size(); i++)
	{
		if (m_asset->Emitters[m_emitters[i].Index].Name == name)
		{
			return static_cast<int>(i);
		}
	}
	return -1;
}

Math::Vector3 EffectComponent::WorldPosition(const EmitterState& state, const Particle& particle) const
{
	return m_asset->Emitters[state.Index].Properties.Flag(P::LocalSpace) ? TransformPoint(m_owner->GetWorldMatrix(), particle.Position) : particle.Position;
}

Math::Vector3 EffectComponent::WorldVelocity(const EmitterState& state, const Particle& particle) const
{
	return m_asset->Emitters[state.Index].Properties.Flag(P::LocalSpace) ? RotateOnly(m_owner->GetWorldMatrix(), particle.Velocity) : particle.Velocity;
}

void EffectComponent::SpawnFromEvents(float deltaTime)
{
	for (EmitterState& state : m_emitters)
	{
		if (!state.Enabled)
		{
			continue;
		}
		const Emitter& emitter = m_asset->Emitters[state.Index];
		for (size_t m = 0; m < emitter.Modules.size(); m++)
		{
			const Module& module = emitter.Modules[m];
			if (!module.Enabled || module.Type != ModuleType::SpawnFromEmitter)
			{
				continue;
			}
			const int source = FindEmitter(module.Text(P::SourceEmitter));
			if (source < 0 || &m_emitters[source] == &state)
			{
				continue;
			}
			const EmitterState& from = m_emitters[source];
			const bool trail = module.Flag(P::SourceTrail);
			Context context = EmitterContext(state);
			const auto event = static_cast<SourceEvent>(module.Option(P::SourceEvent));
			auto spawnAt = [&](const Math::Vector3& position, const Math::Vector3& velocity, uint32_t id, int count)
			{
				context.Seed = id;
				SpawnOrigin origin;
				origin.Position = position;
				origin.Velocity = velocity * Evaluate(module.V(P::SourceInheritVelocity), context, Slot(state.Index, static_cast<int>(m), P::SourceInheritVelocity)).x;
				origin.RibbonId = trail ? id : 0;
				Spawn(state, emitter, count, position, 0.0f, &origin);
			};
			if (event == SourceEvent::PerSecond)
			{
				// Per living source particle, whole particles by a random rounding: the expected count is right
				for (const Particle& p : from.Particles)
				{
					context.Seed = p.Seed;
					const float expected = std::max(Evaluate(module.V(P::SourceCount), context, Slot(state.Index, static_cast<int>(m), P::SourceCount)).x, 0.0f) * deltaTime;
					const int count = static_cast<int>(std::floor(expected + Hash01(p.Seed, m_stepCounter)));
					if (count > 0)
					{
						spawnAt(WorldPosition(from, p), WorldVelocity(from, p), p.Seed, count);
					}
				}
				continue;
			}
			const std::vector<Event>& events = event == SourceEvent::OnSpawn ? from.Spawned : event == SourceEvent::OnDeath ? from.Died : from.Collided;
			for (const Event& e : events)
			{
				context.Seed = e.Id;
				const int count = static_cast<int>(std::round(std::max(Evaluate(module.V(P::SourceCount), context, Slot(state.Index, static_cast<int>(m), P::SourceCount)).x, 0.0f)));
				if (count > 0)
				{
					spawnAt(e.Position, e.Velocity, e.Id, count);
				}
			}
		}
	}
}

void EffectComponent::Spawn(EmitterState& state, const Emitter& emitter, int count, const Math::Vector3& fromPosition, float spreadTime, const SpawnOrigin* origin)
{
	const int maxParticles = std::clamp(emitter.Properties.Option(P::MaxParticles), 1, MaxParticleLimit);
	count = std::min(count, maxParticles - static_cast<int>(state.Particles.size()));
	if (count <= 0)
	{
		return;
	}
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	const Math::Vector3 position = world.GetPosition();
	const bool local = emitter.Properties.Flag(P::LocalSpace);
	const Context emitterContext = EmitterContext(state);

	for (int n = 0; n < count; n++)
	{
		Particle p;
		p.Seed = NextSeed();
		p.Size = Math::Vector2(0.1f, 0.1f);
		p.Color = Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
		p.SpinAxis = RandomDirection(p.Seed, 7);
		Context c = emitterContext;
		c.Seed = p.Seed;

		Math::Vector3 localPosition;
		Math::Vector3 localVelocity;	// object space
		Math::Vector3 worldVelocity;
		// Spawned at another emitter's particle (Spawn From Emitter, Location From Emitter)
		bool fromParticle = origin != nullptr;
		Math::Vector3 particleOrigin = origin ? origin->Position : Math::Vector3();
		if (origin)
		{
			worldVelocity += origin->Velocity;
			p.RibbonId = origin->RibbonId;
		}
		for (size_t m = 0; m < emitter.Modules.size(); m++)
		{
			const Module& module = emitter.Modules[m];
			if (!module.Enabled || module.Info().ModuleStage != Stage::Initialize)
			{
				continue;
			}
			const int mi = static_cast<int>(m);
			auto eval = [&](int param) { return Evaluate(module.V(param), c, Slot(state.Index, mi, param)); };
			const uint32_t slot = Slot(state.Index, mi, 30);
			switch (module.Type)
			{
			case ModuleType::Lifetime:
				p.Lifetime = std::max(eval(P::LifetimeValue).x, 0.001f);
				break;
			case ModuleType::ShapeLocation:
			{
				const Math::Vector3 size = V3(eval(P::ShapeSize));
				const bool surface = module.Flag(P::SurfaceOnly);
				Math::Vector3 point;
				Math::Vector3 outward(0.0f, 1.0f, 0.0f);
				const float r1 = Uniform01(p.Seed, slot), r2 = Uniform01(p.Seed, slot + 1), r3 = Uniform01(p.Seed, slot + 2);
				switch (static_cast<Shape>(module.Option(P::Shape)))
				{
				case Shape::Point:
					outward = RandomDirection(p.Seed, slot + 3);
					break;
				case Shape::Box:
				{
					const Math::Vector3 half = size * 0.5f;
					point = Math::Vector3((r1 * 2.0f - 1.0f) * half.x, (r2 * 2.0f - 1.0f) * half.y, (r3 * 2.0f - 1.0f) * half.z);
					if (surface)
					{
						const float areas[3] = { half.y * half.z, half.x * half.z, half.x * half.y };
						const float pick = Uniform01(p.Seed, slot + 4) * (areas[0] + areas[1] + areas[2]);
						const int axis = pick < areas[0] ? 0 : pick < areas[0] + areas[1] ? 1 : 2;
						const float sign = Uniform01(p.Seed, slot + 5) < 0.5f ? -1.0f : 1.0f;
						(&point.x)[axis] = (&half.x)[axis] * sign;
					}
					outward = SafeNormal(point, Math::Vector3(0.0f, 1.0f, 0.0f));
					break;
				}
				case Shape::Sphere:
				case Shape::Hemisphere:
				{
					outward = RandomDirection(p.Seed, slot + 3);
					if (static_cast<Shape>(module.Option(P::Shape)) == Shape::Hemisphere)
					{
						outward.y = std::abs(outward.y);
					}
					point = outward * (surface ? size.x : size.x * std::cbrt(r1));
					break;
				}
				case Shape::Cylinder:
				case Shape::Ring:
				{
					const float a = r1 * 2.0f * Pi;
					const float radius = surface || static_cast<Shape>(module.Option(P::Shape)) == Shape::Ring ? size.x : size.x * std::sqrt(r2);
					outward = Math::Vector3(std::cos(a), 0.0f, std::sin(a));
					const float height = static_cast<Shape>(module.Option(P::Shape)) == Shape::Cylinder ? (r3 - 0.5f) * size.y : 0.0f;
					point = outward * radius + Math::Vector3(0.0f, height, 0.0f);
					break;
				}
				case Shape::Cone:
				{
					// Base disc of radius x, directions within z degrees of the up axis
					const float a = r1 * 2.0f * Pi;
					const float radius = surface ? size.x : size.x * std::sqrt(r2);
					point = Math::Vector3(std::cos(a) * radius, 0.0f, std::sin(a) * radius);
					const float cosMax = std::cos(Math::ConvertToRadians(std::clamp(size.z, 0.0f, 180.0f)));
					const float cosTheta = cosMax + (1.0f - cosMax) * r3;
					const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
					const float b = Uniform01(p.Seed, slot + 6) * 2.0f * Pi;
					outward = Math::Vector3(std::cos(b) * sinTheta, cosTheta, std::sin(b) * sinTheta);
					break;
				}
				default:
					break;
				}
				localPosition += point + V3(eval(P::ShapeOffset));
				localVelocity += outward * eval(P::NormalSpeed).x;
				break;
			}
			case ModuleType::Velocity:
			{
				const Math::Vector3 v = V3(eval(P::VelocityValue));
				if (module.Flag(P::VelocityWorldSpace))
				{
					worldVelocity += v;
				}
				else
				{
					localVelocity += v;
				}
				const float radial = eval(P::Radial).x;
				if (radial != 0.0f)
				{
					localVelocity += SafeNormal(localPosition, RandomDirection(p.Seed, slot + 8)) * radial;
				}
				break;
			}
			case ModuleType::ConeVelocity:
			{
				const Math::Vector3 axis = SafeNormal(V3(eval(P::ConeDirection)), Math::Vector3(0.0f, 1.0f, 0.0f));
				const float cosMax = std::cos(Math::ConvertToRadians(std::clamp(eval(P::ConeAngle).x, 0.0f, 180.0f)));
				const float cosTheta = cosMax + (1.0f - cosMax) * Uniform01(p.Seed, slot);
				const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
				const float b = Uniform01(p.Seed, slot + 1) * 2.0f * Pi;
				// A direction around the axis
				const Math::Vector3 helper = std::abs(axis.y) < 0.99f ? Math::Vector3(0.0f, 1.0f, 0.0f) : Math::Vector3(1.0f, 0.0f, 0.0f);
				const Math::Vector3 t = SafeNormal(axis.Cross(helper), Math::Vector3(1.0f, 0.0f, 0.0f));
				const Math::Vector3 bt = axis.Cross(t);
				const Math::Vector3 direction = axis * cosTheta + (t * std::cos(b) + bt * std::sin(b)) * sinTheta;
				localVelocity += direction * eval(P::ConeSpeed).x;
				break;
			}
			case ModuleType::InheritVelocity:
				worldVelocity += m_emitterVelocity * eval(P::InheritShare).x;
				break;
			case ModuleType::InitialSize:
			{
				const Math::Vector4 s = eval(P::SizeValue);
				p.Size = Math::Vector2(std::max(s.x, 0.0f), std::max(module.Flag(P::SizeUniform) ? s.x : s.y, 0.0f));
				break;
			}
			case ModuleType::InitialRotation:
				p.Rotation = Math::ConvertToRadians(eval(P::RotationAngle).x);
				p.RotationRate = Math::ConvertToRadians(eval(P::RotationRate).x);
				if (!module.Flag(P::RandomAxis))
				{
					p.SpinAxis = Math::Vector3(0.0f, 1.0f, 0.0f);
				}
				break;
			case ModuleType::InitialColor:
				p.Color = eval(P::ColorValue);
				break;
			case ModuleType::LocationFromEmitter:
			{
				const int source = FindEmitter(module.Text(P::LocationSource));
				if (source >= 0 && !m_emitters[source].Particles.empty() && &m_emitters[source] != &state)
				{
					const EmitterState& from = m_emitters[source];
					const size_t pick = std::min(static_cast<size_t>(Uniform01(p.Seed, slot) * from.Particles.size()), from.Particles.size() - 1);
					fromParticle = true;
					particleOrigin = WorldPosition(from, from.Particles[pick]);
					worldVelocity += WorldVelocity(from, from.Particles[pick]) * eval(P::LocationInheritVelocity).x;
				}
				break;
			}
			default:
				break;
			}
		}

		// Into the particles' space
		if (fromParticle)
		{
			// At the source particle, the shape's offsets turned with the object
			const Math::Vector3 worldPosition = particleOrigin + RotateOnly(world, localPosition);
			p.Position = local ? TransformPoint(world.GetInverse(), worldPosition) : worldPosition;
			p.Velocity = local ? localVelocity + RotateOnly(world.GetInverse(), worldVelocity) : RotateOnly(world, localVelocity) + worldVelocity;
		}
		else if (local)
		{
			p.Position = localPosition;
			p.Velocity = localVelocity + RotateOnly(world.GetInverse(), worldVelocity);
		}
		else
		{
			// Along the emitter's path since the last step
			p.Position = TransformPoint(world, localPosition) + (fromPosition - position);
			p.Velocity = RotateOnly(world, localVelocity) + worldVelocity;
		}
		p.SpawnIndex = state.SpawnCounter++;
		state.Particles.push_back(p);
		state.Spawned.push_back(Event{ WorldPosition(state, p), WorldVelocity(state, p), p.Seed });
	}
	// New particles of a step are spread over it: their ages and places along the path differ, a fast emitter
	// leaves a line instead of clumps
	if (spreadTime > 0.0f)
	{
		const size_t first = state.Particles.size() - static_cast<size_t>(count);
		const Math::Vector3 moved = position - fromPosition;
		for (size_t i = first; i < state.Particles.size(); i++)
		{
			Particle& p = state.Particles[i];
			const float fraction = (static_cast<float>(i - first) + Uniform01(p.Seed, 99)) / static_cast<float>(count);
			const float age = (1.0f - fraction) * spreadTime;
			p.Age = std::min(age, p.Lifetime * 0.999f);
			if (!local && !origin)
			{
				p.Position += moved * fraction;
			}
			p.Position += p.Velocity * p.Age;
		}
	}
}

// ---------------------------------------------------------------------- drawing
void EffectComponent::BuildBatches()
{
	m_lights.clear();
	if (!m_asset)
	{
		return;
	}
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	const Math::Vector3 camera = Render::GetCameraPosition();
	std::vector<Drawn> drawn;
	for (EmitterState& state : m_emitters)
	{
		const Emitter& emitter = m_asset->Emitters[state.Index];
		for (ParticleRenderer::Batch& batch : state.Batches)
		{
			batch.Particles.clear();
		}
		if (state.Particles.empty())
		{
			continue;
		}
		const bool local = emitter.Properties.Flag(P::LocalSpace);
		const Context emitterContext = EmitterContext(state);

		// Every particle's values for drawing, once for every renderer
		drawn.resize(state.Particles.size());
		for (size_t i = 0; i < state.Particles.size(); i++)
		{
			const Particle& p = state.Particles[i];
			Drawn& d = drawn[i];
			Context c = emitterContext;
			c.ParticleAge = std::clamp(p.Age / p.Lifetime, 0.0f, 1.0f);
			c.Speed = p.Velocity.Length();
			c.Size = p.Size.x;
			c.Seed = p.Seed;
			d.Position = local ? TransformPoint(world, p.Position) : p.Position;
			d.Velocity = local ? RotateOnly(world, p.Velocity) : p.Velocity;
			c.CameraDistance = (d.Position - camera).Length();
			d.CameraDistance = c.CameraDistance;
			d.ParticleAge = c.ParticleAge;
			d.Color = p.Color;
			d.Size = p.Size;
			float rotationRate = p.RotationRate;
			d.Frame = -1.0f;
			Math::Vector3 orbit;
			for (size_t m = 0; m < emitter.Modules.size(); m++)
			{
				const Module& module = emitter.Modules[m];
				if (!module.Enabled)
				{
					continue;
				}
				const int mi = static_cast<int>(m);
				auto eval = [&](int param) { return Evaluate(module.V(param), c, Slot(state.Index, mi, param)); };
				switch (module.Type)
				{
				case ModuleType::ColorOverLife:
				{
					const Math::Vector4 v = eval(P::ColorLife);
					const auto mode = static_cast<LifeMode>(module.Option(P::ColorLifeMode));
					// Per component: Vector4's operators leave w out
					d.Color = mode == LifeMode::Set ? v : mode == LifeMode::Add ? Math::Vector4(d.Color.x + v.x, d.Color.y + v.y, d.Color.z + v.z, d.Color.w + v.w)
						: Math::Vector4(d.Color.x * v.x, d.Color.y * v.y, d.Color.z * v.z, d.Color.w * v.w);
					break;
				}
				case ModuleType::SizeOverLife:
				{
					const Math::Vector4 v = eval(P::SizeLife);
					const auto mode = static_cast<LifeMode>(module.Option(P::SizeLifeMode));
					d.Size = mode == LifeMode::Set ? Math::Vector2(v.x, v.y) : mode == LifeMode::Add ? Math::Vector2(d.Size.x + v.x, d.Size.y + v.y)
						: Math::Vector2(d.Size.x * v.x, d.Size.y * v.y);
					break;
				}
				case ModuleType::SizeBySpeed:
				{
					const Math::Vector4 scale = eval(P::SpeedScale);
					const Math::Vector4 maximum = eval(P::SpeedMaxScale);
					if (scale.x > 0.0f) d.Size.x *= std::clamp(c.Speed * scale.x, 1.0f, std::max(maximum.x, 1.0f));
					if (scale.y > 0.0f) d.Size.y *= std::clamp(c.Speed * scale.y, 1.0f, std::max(maximum.y, 1.0f));
					break;
				}
				case ModuleType::RotationRateOverLife:
					rotationRate = p.RotationRate * eval(P::RateMultiplier).x;
					break;
				case ModuleType::SubUV:
					d.Frame = eval(P::FrameIndex).x;
					break;
				case ModuleType::DynamicParameters:
					d.Dynamic = eval(P::Dynamic);
					break;
				case ModuleType::Orbit:
				{
					const Math::Vector3 offset = V3(eval(P::OrbitOffset));
					const Math::Vector3 turns = V3(eval(P::OrbitRate)) * (p.Age * 2.0f * Pi);
					Math::Vector3 o = Rotate(offset, Math::Vector3(1.0f, 0.0f, 0.0f), turns.x);
					o = Rotate(o, Math::Vector3(0.0f, 1.0f, 0.0f), turns.y);
					o = Rotate(o, Math::Vector3(0.0f, 0.0f, 1.0f), turns.z);
					orbit += o;
					break;
				}
				default:
					break;
				}
			}
			if (orbit.LengthSquared() > 0.0f)
			{
				d.Position += local ? RotateOnly(world, orbit) : orbit;
			}
			// Integrated rate: the angle at birth plus the (possibly scaled) rate over the life
			d.Rotation = p.Rotation + rotationRate * p.Age;
			d.Size = Math::Vector2(std::max(d.Size.x, 0.0f), std::max(d.Size.y, 0.0f));
		}

		for (size_t r = 0; r < state.Batches.size() && r < emitter.Renderers.size(); r++)
		{
			const Module& renderer = emitter.Renderers[r];
			if (!renderer.Enabled)
			{
				continue;
			}
			auto constant = [&](int param) { return Evaluate(renderer.V(param), emitterContext, 0); };
			ParticleRenderer::Batch& batch = state.Batches[r];
			batch.HasSortCenter = true;
			batch.SortCenter = world.GetPosition();
			auto useTexture = [&](const std::string& textureName)
			{
				if (textureName != state.BatchTextures[r])
				{
					state.BatchTextures[r] = textureName;
					batch.Image = textureName.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<Texture>(textureName, true);
					if (!textureName.empty() && !batch.Image)
					{
						Logger::Warning("Effect texture {} not found, drawing soft dots", textureName);
					}
				}
			};
			// Particle shader materials (Sprite / Ribbon Renderer's Material)
			auto useMaterial = [&](const std::string& materialName)
			{
				const std::string current = batch.Material ? batch.Material->GetFilename() : std::string();
				if (materialName != current)
				{
					batch.Material = materialName.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialName, true);
					if (!materialName.empty() && !batch.Material)
					{
						Logger::Warning("Effect material {} not found", materialName);
					}
				}
			};
			auto fillShaderData = [&](ParticleRenderer::GpuParticle& g, const Particle& p, const Drawn& d)
			{
				g.Dynamic = d.Dynamic;
				g.Age = d.ParticleAge;
				g.Random = Uniform01(p.Seed, 91);
				g.Padding2[0] = g.Padding2[1] = 0.0f;
			};
			auto growBounds = [&batch](const Math::Vector3& position, float reach)
			{
				batch.BoundsMin = Math::Vector3(std::min(batch.BoundsMin.x, position.x - reach), std::min(batch.BoundsMin.y, position.y - reach), std::min(batch.BoundsMin.z, position.z - reach));
				batch.BoundsMax = Math::Vector3(std::max(batch.BoundsMax.x, position.x + reach), std::max(batch.BoundsMax.y, position.y + reach), std::max(batch.BoundsMax.z, position.z + reach));
			};
			batch.BoundsMin = Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX);
			batch.BoundsMax = Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);

			switch (renderer.Type)
			{
			case ModuleType::SpriteRenderer:
			{
				useTexture(renderer.Text(P::Texture));
				useMaterial(renderer.Text(P::SpriteMaterial));
				batch.Kind = 0;
				batch.Shape = renderer.Option(P::SpriteShape);
				batch.Blend = renderer.Option(P::Blend);
				batch.Facing = renderer.Option(P::Facing);
				batch.Columns = std::max(renderer.Option(P::Columns), 1);
				batch.Rows = std::max(renderer.Option(P::Rows), 1);
				const int frames = renderer.Option(P::Frames) > 0 ? renderer.Option(P::Frames) : batch.Columns * batch.Rows;
				batch.Frames = std::max(frames, 1);
				const auto frameMode = static_cast<FrameMode>(renderer.Option(P::FrameMode));
				batch.BlendFrames = renderer.Flag(P::BlendFrames) && frameMode != FrameMode::Random;
				batch.Lit = renderer.Flag(P::Lit);
				batch.Translucency = constant(P::Translucency).x;
				batch.SoftDistance = constant(P::SoftDistance).x;
				batch.AlphaCutoff = constant(P::AlphaCutoff).x;
				batch.Roughness = constant(P::Roughness).x;
				batch.TextureCurve = constant(P::TextureCurve).x;
				const float cycles = std::max(constant(P::Cycles).x, 0.01f);
				const bool tumble = static_cast<Facing>(batch.Facing) == Facing::Tumble;

				batch.Particles.resize(state.Particles.size());
				std::vector<float> keys(state.Particles.size());
				const bool depthSort = renderer.Flag(P::SortParticles) && batch.Blend == static_cast<int>(BlendMode::Transparent);
				const auto order = static_cast<SortMode>(emitter.Properties.Option(P::Sort));
				for (size_t i = 0; i < state.Particles.size(); i++)
				{
					const Particle& p = state.Particles[i];
					const Drawn& d = drawn[i];
					float frame = std::max(d.Frame, 0.0f);
					if (frameMode == FrameMode::OverLifetime)
					{
						const float total = cycles * static_cast<float>(batch.Frames);
						frame = std::min(d.ParticleAge * total, total - 1.0f);
					}
					else if (frameMode == FrameMode::Random)
					{
						frame = std::floor(Uniform01(p.Seed, 77) * static_cast<float>(batch.Frames));
					}
					ParticleRenderer::GpuParticle& g = batch.Particles[i];
					g.Position = d.Position;
					g.Size = d.Size.x;
					g.Length = d.Size.y;
					g.Color = d.Color;
					g.Axis = tumble ? p.SpinAxis : d.Velocity;
					g.Rotation = d.Rotation;
					g.Frame = frame;
					g.Stretch = 0.0f;
					g.Padding = 0.0f;
					fillShaderData(g, p, d);
					// To the card's corner whichever way it is turned
					growBounds(d.Position, 0.5f * std::sqrt(g.Size * g.Size + g.Length * g.Length));
					keys[i] = depthSort ? d.CameraDistance
						: order == SortMode::OldestFirst ? -static_cast<float>(p.SpawnIndex) : order == SortMode::NewestFirst ? static_cast<float>(p.SpawnIndex) : -static_cast<float>(i);
				}
				// Far (or first drawn) particles first
				std::vector<uint32_t> indices(batch.Particles.size());
				for (uint32_t i = 0; i < indices.size(); i++) indices[i] = i;
				std::sort(indices.begin(), indices.end(), [&keys](uint32_t x, uint32_t y) { return keys[x] > keys[y]; });
				std::vector<ParticleRenderer::GpuParticle> sorted(batch.Particles.size());
				for (size_t i = 0; i < indices.size(); i++) sorted[i] = batch.Particles[indices[i]];
				batch.Particles.swap(sorted);
				break;
			}
			case ModuleType::RibbonRenderer:
			{
				// Particles in ribbon order: by ribbon, then by spawn order. One strip per ribbon, the vertex shader
				// leaves out the segments between two ribbons
				useTexture(renderer.Text(P::RibbonTexture));
				useMaterial(renderer.Text(P::RibbonMaterial));
				batch.Kind = 1;
				batch.Shape = renderer.Option(P::RibbonShape);
				batch.Blend = renderer.Option(P::RibbonBlend);
				batch.Facing = 0;
				batch.Columns = batch.Rows = batch.Frames = 1;
				batch.BlendFrames = false;
				batch.Lit = renderer.Flag(P::RibbonLit);
				batch.Translucency = constant(P::RibbonTranslucency).x;
				batch.SoftDistance = constant(P::RibbonSoftDistance).x;
				batch.TextureCurve = constant(P::RibbonTextureCurve).x;
				batch.MinPixelWidth = std::max(constant(P::RibbonMinPixels).x, 0.0f);
				const float widthScale = constant(P::RibbonWidth).x;
				const bool tile = static_cast<RibbonUV>(renderer.Option(P::RibbonUV)) == RibbonUV::Tile;
				const float tileLength = std::max(constant(P::RibbonTileLength).x, 0.01f);
				std::vector<uint32_t> indices(state.Particles.size());
				for (uint32_t i = 0; i < indices.size(); i++) indices[i] = i;
				std::sort(indices.begin(), indices.end(), [&state](uint32_t x, uint32_t y)
				{
					const Particle& a = state.Particles[x];
					const Particle& b = state.Particles[y];
					return a.RibbonId != b.RibbonId ? a.RibbonId < b.RibbonId : a.SpawnIndex > b.SpawnIndex;
				});
				batch.Particles.resize(indices.size());
				size_t start = 0;
				while (start < indices.size())
				{
					size_t end = start;
					const uint32_t ribbon = state.Particles[indices[start]].RibbonId;
					while (end < indices.size() && state.Particles[indices[end]].RibbonId == ribbon) end++;
					// u along the ribbon: the distance from its head (newest particle)
					float total = 0.0f;
					std::vector<float> distance(end - start, 0.0f);
					for (size_t i = start + 1; i < end; i++)
					{
						total += (drawn[indices[i]].Position - drawn[indices[i - 1]].Position).Length();
						distance[i - start] = total;
					}
					for (size_t i = start; i < end; i++)
					{
						const Drawn& d = drawn[indices[i]];
						ParticleRenderer::GpuParticle& g = batch.Particles[i];
						g.Position = d.Position;
						g.Size = d.Size.x * widthScale;
						g.Length = 0.0f;
						g.Color = d.Color;
						g.Axis = d.Velocity;
						g.Rotation = 0.0f;
						g.Frame = tile ? distance[i - start] / tileLength : (total > 0.0f ? distance[i - start] / total : 0.0f);
						g.Stretch = 0.0f;
						std::memcpy(&g.Padding, &ribbon, sizeof(float));
						fillShaderData(g, state.Particles[indices[i]], d);
						growBounds(d.Position, g.Size * 0.5f);					}
					start = end;
				}
				break;
			}
			case ModuleType::MeshRenderer:
			{
				// Through the mesh pipeline: lit, in shadows, culled per instance
				const std::string& modelName = renderer.Text(P::MeshModel);
				const auto model = modelName.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<Model>(modelName, true);
				if (!model)
				{
					break;
				}
				const std::string& materialName = renderer.Text(P::MeshMaterial);
				const auto overrideMaterial = materialName.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialName, true);
				const Math::Vector3 scale = V3(constant(P::MeshScale));
				const auto facing = static_cast<MeshFacing>(renderer.Option(P::MeshFacing));
				for (size_t i = 0; i < state.Particles.size(); i++)
				{
					const Particle& p = state.Particles[i];
					const Drawn& d = drawn[i];
					Math::Vector3 x, y, z;
					if (facing == MeshFacing::Velocity)
					{
						y = SafeNormal(d.Velocity, Math::Vector3(0.0f, 1.0f, 0.0f));
						const Math::Vector3 helper = std::abs(y.y) < 0.99f ? Math::Vector3(0.0f, 1.0f, 0.0f) : Math::Vector3(1.0f, 0.0f, 0.0f);
						x = SafeNormal(helper.Cross(y), Math::Vector3(1.0f, 0.0f, 0.0f));
						z = x.Cross(y);
						x = Rotate(x, y, d.Rotation);
						z = Rotate(z, y, d.Rotation);
					}
					else if (facing == MeshFacing::Tumble)
					{
						x = Rotate(Math::Vector3(1.0f, 0.0f, 0.0f), p.SpinAxis, d.Rotation);
						y = Rotate(Math::Vector3(0.0f, 1.0f, 0.0f), p.SpinAxis, d.Rotation);
						z = Rotate(Math::Vector3(0.0f, 0.0f, 1.0f), p.SpinAxis, d.Rotation);
					}
					else
					{
						const Math::Vector3 up = SafeNormal(TransformDirection(world, Math::Vector3(0.0f, 1.0f, 0.0f)), Math::Vector3(0.0f, 1.0f, 0.0f));
						x = Rotate(SafeNormal(TransformDirection(world, Math::Vector3(1.0f, 0.0f, 0.0f)), Math::Vector3(1.0f, 0.0f, 0.0f)), up, d.Rotation);
						y = up;
						z = x.Cross(y) * -1.0f;
						z = SafeNormal(z, Math::Vector3(0.0f, 0.0f, 1.0f));
					}
					const float size = d.Size.x;
					Math::Matrix matrix;
					matrix.data[0][0] = x.x * size * scale.x; matrix.data[0][1] = x.y * size * scale.x; matrix.data[0][2] = x.z * size * scale.x; matrix.data[0][3] = 0.0f;
					matrix.data[1][0] = y.x * size * scale.y; matrix.data[1][1] = y.y * size * scale.y; matrix.data[1][2] = y.z * size * scale.y; matrix.data[1][3] = 0.0f;
					matrix.data[2][0] = z.x * size * scale.z; matrix.data[2][1] = z.y * size * scale.z; matrix.data[2][2] = z.z * size * scale.z; matrix.data[2][3] = 0.0f;
					matrix.data[3][0] = d.Position.x; matrix.data[3][1] = d.Position.y; matrix.data[3][2] = d.Position.z; matrix.data[3][3] = 1.0f;
					// Every sub mesh with its own placement in the model
					std::vector<const SubMesh*> stack{ &model->m_root };
					auto& materials = model->GetMaterials();
					while (!stack.empty())
					{
						const SubMesh* sub = stack.back();
						stack.pop_back();
						if (sub->m_mesh)
						{
							std::shared_ptr<IMaterial> material = overrideMaterial;
							if (!material && sub->m_materialIndex >= 0 && sub->m_materialIndex < static_cast<int>(materials.size()))
							{
								material = materials[sub->m_materialIndex];
							}
							if (material)
							{
								Render::DrawInstance(sub->m_mesh, material, sub->m_localMatrix * matrix);
							}
						}
						for (const SubMesh& child : sub->m_submeshes)
						{
							stack.push_back(&child);
						}
					}
				}
				break;
			}
			case ModuleType::LightRenderer:
			{
				const Math::Vector4 tint = constant(P::LightColor);
				const float radiusScale = std::max(constant(P::LightRadius).x, 0.0f);
				const float intensity = std::max(constant(P::LightIntensity).x, 0.0f);
				const float fraction = std::clamp(constant(P::LightFraction).x, 0.0f, 1.0f);
				const int maxLights = std::max(renderer.Option(P::LightMax), 0);
				int count = 0;
				for (size_t i = 0; i < state.Particles.size() && count < maxLights; i++)
				{
					const Particle& p = state.Particles[i];
					if (Uniform01(p.Seed, 91) >= fraction)
					{
						continue;
					}
					const Drawn& d = drawn[i];
					// The particle's hue only: converted particles carry their material's glow in the color (x10..x50),
					// which made every light that much brighter
					const Math::Vector4 color(d.Color.x * tint.x, d.Color.y * tint.y, d.Color.z * tint.z, std::clamp(d.Color.w * tint.w, 0.0f, 1.0f));
					const float peak = std::max({ color.x, color.y, color.z, 1e-4f });
					const float tintPeak = std::max({ tint.x, tint.y, tint.z, 0.0f });
					const float radius = std::max(d.Size.x * radiusScale, 0.05f);
					Light light{};
					light.Type = Light::LightType::Point;
					auto channel = [peak](float v) { return static_cast<uint8_t>(std::clamp(std::pow(std::max(v / peak, 0.0f), 1.0f / 2.2f), 0.0f, 1.0f) * 255.0f + 0.5f); };
					light.Color = Color{ channel(color.x), channel(color.y), channel(color.z), 255 };
					// Reaches the radius at full strength (range = sqrt(attenuation / 0.005)), brighter colors and
					// the intensity push it further, the alpha fades it
					light.Attenuation = std::max(intensity * tintPeak * color.w, 0.0f);
					light.Range = radius;
					light.CastShadows = false;
					light.Position = d.Position;
					if (light.Attenuation > 1e-4f)
					{
						m_lights.push_back(light);
						count++;
					}
				}
				break;
			}
			default:
				break;
			}
		}
	}
	UpdateDrawOrder(camera);
	// After every push_back, the pointers stay valid until the next frame's BuildBatches
	for (const Light& light : m_lights)
	{
		Render::DrawLight(&light);
	}
}

// The order the effect's blended batches draw in (Batch::SortOrder; the effect sorts as one at its object among
// the scene's transparent surfaces). List order like Cascade / Niagara (flames listed after the smoke draw over its
// base), except where an emitter is clearly in front of another: its smoothed box center 1 m nearer along the view
// than the other's (smoke above a fire seen from above). A pair goes back to list order only once that is under
// 0.5 m (hysteresis). Sorting by box center depth alone swapped emitters at about the same depth every few
// frames as their boxes changed (flicker), and counted a smoke column as in front of the fire seen from the side
void EffectComponent::UpdateDrawOrder(const Math::Vector3& camera)
{
	const Math::Vector3 forward = Render::GetCameraDirection();
	const float blend = 1.0f - std::exp(-std::max(TimeManager::GetDeltaTime(), 0.0f) / 0.3f);
	struct Entry { int Key; float Center; float Near; ParticleRenderer::Batch* Batch; };
	std::vector<Entry> entries;
	for (EmitterState& state : m_emitters)
	{
		state.SortCenters.resize(state.Batches.size());
		state.SortExtents.resize(state.Batches.size());
		state.SortCenterValid.resize(state.Batches.size(), false);
		for (size_t r = 0; r < state.Batches.size(); r++)
		{
			ParticleRenderer::Batch& batch = state.Batches[r];
			if (batch.Particles.empty() || batch.IsOpaque())
			{
				state.SortCenterValid[r] = false;
				continue;
			}
			const Math::Vector3 center = (batch.BoundsMin + batch.BoundsMax) * 0.5f;
			const Math::Vector3 extent = (batch.BoundsMax - batch.BoundsMin) * 0.5f;
			Math::Vector3& smoothCenter = state.SortCenters[r];
			Math::Vector3& smoothExtent = state.SortExtents[r];
			if (state.SortCenterValid[r])
			{
				smoothCenter = smoothCenter + (center - smoothCenter) * blend;
				smoothExtent = smoothExtent + (extent - smoothExtent) * blend;
			}
			else
			{
				smoothCenter = center;
				smoothExtent = extent;
			}
			state.SortCenterValid[r] = true;
			const Math::Vector3 d = smoothCenter - camera;
			const float depth = d.x * forward.x + d.y * forward.y + d.z * forward.z;
			const float reach = std::abs(forward.x) * smoothExtent.x + std::abs(forward.y) * smoothExtent.y + std::abs(forward.z) * smoothExtent.z;
			entries.push_back({ state.Index * 16 + static_cast<int>(r), depth, depth - reach, &batch });
		}
	}
	// Last frame's order, new batches in list order after them
	std::vector<Entry> ordered;
	for (int key : m_drawOrder)
	{
		auto it = std::find_if(entries.begin(), entries.end(), [key](const Entry& e) { return e.Key == key; });
		if (it != entries.end())
		{
			ordered.push_back(*it);
			entries.erase(it);
		}
	}
	std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.Key < b.Key; });
	ordered.insert(ordered.end(), entries.begin(), entries.end());
	// Smoothed centers, 1 m nearer to leave list order, back under 0.5 m. Box faces didn't work: a flame emitter's
	// box (cards, rising flames) contained its smoke's, so nothing was ever clearly in front
	constexpr float Enter = 1.0f;
	constexpr float Leave = 0.5f;
	for (size_t pass = 0; pass <= ordered.size(); pass++)
	{
		bool swapped = false;
		for (size_t i = 0; i + 1 < ordered.size(); i++)
		{
			const Entry& first = ordered[i];	// drawn first
			const Entry& second = ordered[i + 1];
			const bool swap = first.Key < second.Key
				? first.Center < second.Center - Enter	// list order, the earlier emitter is clearly in front
				: second.Center > first.Center - Leave;	// out of list order: back once that is clearly over
			if (swap)
			{
				std::swap(ordered[i], ordered[i + 1]);
				swapped = true;
			}
		}
		if (!swapped)
		{
			break;
		}
	}
	m_drawOrder.clear();
	for (size_t i = 0; i < ordered.size(); i++)
	{
		m_drawOrder.push_back(ordered[i].Key);
	}

	// Particles sorted together: every blended sprite particle by its own distance, batches drawn in runs. Ribbons
	// (one strip each) and refraction (it reads the scene drawn before it) keep the batch order, after the runs
	int order = 0;
	if (m_asset && m_asset->ParticleSorting != EffectAsset::Sorting::PerEmitter)
	{
		const bool spheres = m_asset->ParticleSorting == EffectAsset::Sorting::ParticleSpheres;
		struct Item { float Key; uint32_t Batch; uint32_t Index; };
		std::vector<Item> sorted;
		std::vector<ParticleRenderer::Batch*> merged;
		for (const Entry& entry : ordered)
		{
			ParticleRenderer::Batch& batch = *entry.Batch;
			batch.Runs.clear();
			const bool refracts = batch.UsesShader() && batch.Material->GetShader()->ReadsSceneColor();
			if (batch.Kind != 0 || refracts)
			{
				continue;
			}
			const uint32_t b = static_cast<uint32_t>(merged.size());
			merged.push_back(&batch);
			for (uint32_t i = 0; i < batch.Particles.size(); i++)
			{
				const ParticleRenderer::GpuParticle& p = batch.Particles[i];
				const Math::Vector3 d = p.Position - camera;
				float key = d.Length();
				if (spheres)
				{
					key -= 0.5f * std::max(p.Size, p.Length > 0.0f ? p.Length : p.Size);
				}
				sorted.push_back({ key, b, i });
			}
		}
		// Far first; the stable sort keeps each batch's own order between equal distances
		std::stable_sort(sorted.begin(), sorted.end(), [](const Item& a, const Item& b) { return a.Key > b.Key; });
		std::vector<std::vector<ParticleRenderer::GpuParticle>> reordered(merged.size());
		for (size_t b = 0; b < merged.size(); b++)
		{
			reordered[b].reserve(merged[b]->Particles.size());
		}
		for (size_t i = 0; i < sorted.size();)
		{
			const uint32_t b = sorted[i].Batch;
			const uint32_t first = static_cast<uint32_t>(reordered[b].size());
			size_t end = i;
			while (end < sorted.size() && sorted[end].Batch == b)
			{
				reordered[b].push_back(merged[b]->Particles[sorted[end].Index]);
				end++;
			}
			merged[b]->Runs.push_back({ first, static_cast<uint32_t>(end - i), order++ });
			i = end;
		}
		for (size_t b = 0; b < merged.size(); b++)
		{
			merged[b]->Particles.swap(reordered[b]);
		}
	}
	else
	{
		for (const Entry& entry : ordered)
		{
			entry.Batch->Runs.clear();
		}
	}
	for (const Entry& entry : ordered)
	{
		if (entry.Batch->Runs.empty())
		{
			entry.Batch->SortOrder = order++;
		}
	}
}

// ---------------------------------------------------------------------- saving
Json::Object EffectComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Effect", Json(m_effectName));
	object.emplace("PlayOnStart", Json(m_playOnStart));
	object.emplace("PreviewInEditor", Json(m_previewInEditor));
	object.emplace("AutoDestroy", Json(m_autoDestroy));
	if (!m_overrides.empty())
	{
		Json::Object parameters;
		for (const auto& [name, v] : m_overrides)
		{
			parameters.emplace(name, Json(Json::Array{ Json(v.x), Json(v.y), Json(v.z), Json(v.w) }));
		}
		object.emplace("Parameters", Json(parameters));
	}
	return object;
}

void EffectComponent::LoadComponent(const rapidjson::Value& object)
{
	if (object.HasMember("PlayOnStart") && object["PlayOnStart"].IsBool()) m_playOnStart = object["PlayOnStart"].GetBool();
	if (object.HasMember("PreviewInEditor") && object["PreviewInEditor"].IsBool()) m_previewInEditor = object["PreviewInEditor"].GetBool();
	if (object.HasMember("AutoDestroy") && object["AutoDestroy"].IsBool()) m_autoDestroy = object["AutoDestroy"].GetBool();
	m_overrides.clear();
	if (object.HasMember("Parameters") && object["Parameters"].IsObject())
	{
		for (auto it = object["Parameters"].MemberBegin(); it != object["Parameters"].MemberEnd(); ++it)
		{
			if (it->value.IsArray() && it->value.Size() == 4)
			{
				m_overrides[it->name.GetString()] = Math::Vector4(it->value[0].GetFloat(), it->value[1].GetFloat(), it->value[2].GetFloat(), it->value[3].GetFloat());
			}
		}
	}
	std::string name;
	if (object.HasMember("Effect") && object["Effect"].IsString())
	{
		name = object["Effect"].GetString();
	}
	// The undo diff loads the same state back every frame: keep the running emitters when nothing changed
	if (name != m_effectName || (!name.empty() && !m_asset))
	{
		SetEffect(name);
	}
	else
	{
		for (const auto& [n, v] : m_overrides)
		{
			m_parameters[n] = v;
		}
	}
}

// ---------------------------------------------------------------------- editor
#ifdef EDITOR
namespace
{
	// A new effect file with one emitter that shows something: a soft upward puff
	std::shared_ptr<EffectAsset> CreateDefaultEffect(const std::string& baseName)
	{
		const std::filesystem::path folder = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Effect>().Folder;
		std::filesystem::create_directories(folder);
		std::string name = baseName;
		for (int i = 2; std::filesystem::exists(folder / (name + ".vfx")); i++)
		{
			name = baseName + " " + std::to_string(i);
		}
		auto asset = std::make_shared<EffectAsset>();
		asset->m_filename = name + ".vfx";
		asset->SetPath(folder / asset->m_filename);
		Emitter emitter = CreateEmitter(GetEmitterTemplates()[1]);
		asset->Emitters.push_back(emitter);
		asset->Save();
		ResourceManager::GetInstance()->AddResource<EffectAsset>(asset);
		return ResourceManager::GetInstance()->GetResource<EffectAsset>(asset->m_filename, true);
	}
}

void EffectComponent::ComponentEditor()
{
	ImGui::TextUnformatted("Effect");
	ImGui::SameLine();
	const std::string label = m_effectName.empty() ? std::string("Drop a .vfx effect here") : m_effectName;
	ImGui::Button((label + "##EffectAsset").c_str(), ImVec2(-1.0f, 0.0f));
	std::shared_ptr<EffectAsset> dropped;
	if (Editor::GetInstance()->GetDropResource(dropped) && dropped)
	{
		SetEffect(dropped->GetFilename());
	}
	if (ImGui::Button("New Effect##Effect"))
	{
		const auto asset = CreateDefaultEffect(m_owner->GetName().empty() ? std::string("New Effect") : m_owner->GetName());
		if (asset)
		{
			SetEffect(asset->GetFilename());
		}
	}
	ImGui::SetItemTooltip("Writes a new effect file (Effects/<object name>.vfx) with one emitter and uses it");
	if (!m_asset)
	{
		return;
	}
	ImGui::SameLine();
	if (ImGui::Button("Edit##Effect"))
	{
		Editor::GetInstance()->GetPrefabEditor()->Open(m_asset);
	}
	ImGui::SetItemTooltip("Opens the effect in the effect editor (the prefab editor's window)");
	ImGui::SameLine();
	if (ImGui::Button(IsPlaying() ? "Restart##Effect" : "Play##Effect"))
	{
		Restart();
	}
	ImGui::SameLine();
	if (ImGui::Button("Stop##Effect"))
	{
		Stop();
	}
	ImGui::SameLine();
	ImGui::Text("%d particles", GetParticleCount());
	ImGui::Checkbox("Play On Start##Effect", &m_playOnStart);
	ImGui::SameLine();
	ImGui::Checkbox("Preview In Editor##Effect", &m_previewInEditor);
	ImGui::Checkbox("Auto Destroy##Effect", &m_autoDestroy);
	ImGui::SetItemTooltip("Objects spawned while playing are destroyed when the effect has finished");

	if (!m_asset->Parameters.empty() && ImGui::CollapsingHeader("Parameters##Effect", ImGuiTreeNodeFlags_DefaultOpen))
	{
		for (const UserParameter& parameter : m_asset->Parameters)
		{
			Math::Vector4 value = GetParameter(parameter.Name);
			if (ImGui::DragFloat4((parameter.Name + "##EffectParameter").c_str(), &value.x, 0.01f))
			{
				m_overrides[parameter.Name] = value;
				m_parameters[parameter.Name] = value;
			}
			if (m_overrides.count(parameter.Name))
			{
				ImGui::SameLine();
				if (ImGui::SmallButton(("Reset##" + parameter.Name).c_str()))
				{
					m_overrides.erase(parameter.Name);
					m_parameters[parameter.Name] = parameter.Default;
				}
			}
		}
	}
	if (ImGui::CollapsingHeader("Emitters##Effect", ImGuiTreeNodeFlags_DefaultOpen))
	{
		for (EmitterState& state : m_emitters)
		{
			const Emitter& emitter = m_asset->Emitters[state.Index];
			bool enabled = state.Enabled;
			if (ImGui::Checkbox((emitter.Name + "##EffectEmitter" + std::to_string(state.Index)).c_str(), &enabled))
			{
				SetEmitterEnabled(emitter.Name, enabled);
			}
			ImGui::SameLine();
			ImGui::TextDisabled("%d", static_cast<int>(state.Particles.size()));
		}
	}
}

void EffectComponent::DrawGizmos(bool selected)
{
	if (!selected || !m_asset)
	{
		return;
	}
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	const Math::Vector3 center = world.GetPosition();
	const Math::Vector3 x = SafeNormal(TransformDirection(world, Math::Vector3(1, 0, 0)), Math::Vector3(1, 0, 0));
	const Math::Vector3 y = SafeNormal(TransformDirection(world, Math::Vector3(0, 1, 0)), Math::Vector3(0, 1, 0));
	const Math::Vector3 z = SafeNormal(TransformDirection(world, Math::Vector3(0, 0, 1)), Math::Vector3(0, 0, 1));
	const Math::Vector4 color(1.0f, 0.6f, 0.85f, 0.7f);
	Context context;
	context.Parameters = &m_parameters;
	for (const Emitter& emitter : m_asset->Emitters)
	{
		for (const Module& module : emitter.Modules)
		{
			if (!module.Enabled || module.Type != ModuleType::ShapeLocation)
			{
				continue;
			}
			const Math::Vector3 size = V3(Evaluate(module.V(P::ShapeSize), context, 0));
			const Math::Vector3 offset = V3(Evaluate(module.V(P::ShapeOffset), context, 0));
			const Math::Vector3 c = TransformPoint(world, offset);
			switch (static_cast<Shape>(module.Option(P::Shape)))
			{
			case Shape::Box:
				Render::DrawWireBox(c, x, y, z, size * 0.5f, color);
				break;
			case Shape::Sphere:
			case Shape::Hemisphere:
				Render::DrawWireSphere(c, size.x, color);
				break;
			case Shape::Cylinder:
				Render::DrawWireCircle(c + y * (size.y * 0.5f), x, z, size.x, color);
				Render::DrawWireCircle(c - y * (size.y * 0.5f), x, z, size.x, color);
				break;
			case Shape::Cone:
			case Shape::Ring:
				Render::DrawWireCircle(c, x, z, size.x, color);
				break;
			default:
				break;
			}
		}
	}
	Render::DrawLine(center, center + y * 0.5f, Math::Vector4(0.4f, 1.0f, 0.4f, 1.0f));
}
#endif
