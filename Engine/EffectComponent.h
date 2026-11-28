#pragma once
#include "pch.h"
#include "Component.h"
#include "Effect.h"
#include "ParticleRenderer.h"
#include "Matrix.h"
#include "Vector2.h"
#include "Light.h"

// Plays a particle effect (.vfx, Effect.h) on its object: every emitter of the effect is simulated on the CPU
// (Update while playing, Render in the editor as a preview) and every sprite renderer of an emitter is one
// ParticleRenderer::Batch drawn by the transparent pass, or the G-buffer and shadow passes when opaque.
// User guide: Docs/Particles.md
class EffectComponent : public Component
{
public:
	EffectComponent(GameObject* owner);
	EffectComponent(GameObject* owner, EffectComponent* other);
	Component::Type GetComponentType() override { return Component::Type::Particle; };

	void Start() override;
	void Reset() override;
	void Update(float deltaTime) override;
	void Render() override;

	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

	// Scripting
	void Play();				// restarts every emitter's loop (clears nothing)
	void Stop();				// stops spawning, living particles finish (a trail still reaches where the object was moved to first)
	void Clear();				// removes every particle
	void Restart() { Clear(); Play(); }
	void Emit(int count);		// spawns now in every emitter, playing or not
	bool IsPlaying() const;
	bool IsAlive() const;
	int GetParticleCount() const;
	void SetEffect(const std::string& name);
	const std::string& GetEffectName() const { return m_effectName; }
	const std::shared_ptr<EffectAsset>& GetAsset() const { return m_asset; }
	// The effect's user parameters (Value mode Parameter, curves over a User input)
	void SetParameter(const std::string& name, const Math::Vector4& value);
	Math::Vector4 GetParameter(const std::string& name) const;
	void SetEmitterEnabled(const std::string& name, bool enabled);

	// Runs the simulation (Update while playing, the editor preview, PreviewSeek)
	void Simulate(float deltaTime);
	// Seconds since Play
	float GetTime() const;
	int GetEmitterParticleCount(int emitter) const;
	// Effect editor: the preview pauses or runs slower / faster, seeking replays the effect from its start to a time
	void SetPreviewPaused(bool paused) { m_previewPaused = paused; }
	bool IsPreviewPaused() const { return m_previewPaused; }
	void SetPreviewSpeed(float speed) { m_previewSpeed = speed; }
	float GetPreviewSpeed() const { return m_previewSpeed; }
	void PreviewSeek(float time);
	// Effect editor: moves the object along a path while previewing (ribbons and trails need movement to show).
	// The path is a function of the effect's time, so scrubbing replays the same motion. Never while playing
	enum class PreviewMotion { None, Circle, FigureEight, Line, Vertical };
	// height lifts the path above the object's position (the preview's emitter stands on its floor: a path at its height
	// drew ribbons half inside the floor). The vertical circle's lowest point is at that height
	void SetPreviewMotion(PreviewMotion motion, float radius, float speed, float height);
	PreviewMotion GetPreviewMotion() const { return m_previewMotion; }
	float GetPreviewMotionRadius() const { return m_previewMotionRadius; }
	float GetPreviewMotionSpeed() const { return m_previewMotionSpeed; }
	float GetPreviewMotionHeight() const { return m_previewMotionHeight; }
	// The longest particle lifetime of the emitters with a ribbon renderer (random ranges: the high end), 0 without ribbons.
	// The effect editor picks a preview speed from it, so a short lived tracer still leaves a visible trail
	float GetRibbonLifetime() const;

private:
	void ApplyPreviewMotion(float time);
	struct Particle
	{
		Math::Vector3 Position;		// world, or object space with Local Space
		Math::Vector3 Velocity;
		float Age = 0.0f;
		float Lifetime = 1.0f;
		Math::Vector2 Size;			// width, length at birth
		Math::Vector4 Color;		// linear, at birth
		float Rotation = 0.0f;		// radians
		float RotationRate = 0.0f;	// radians per second at birth
		Math::Vector3 SpinAxis;		// tumble facing
		uint32_t Seed = 0;			// also the particle's id (trails of spawned particles refer to it)
		uint32_t RibbonId = 0;		// the ribbon it belongs to: 0 = the emitter's own, else the source particle's id
		uint32_t SpawnIndex = 0;	// spawn order, ribbons connect particles in it
		int Collisions = 0;
	};

	// Something that happened to a particle this step, other emitters spawn from it (Spawn From Emitter)
	struct Event
	{
		Math::Vector3 Position;		// world
		Math::Vector3 Velocity;		// world
		uint32_t Id = 0;
	};

	// Where a particle spawned by another emitter's particle starts
	struct SpawnOrigin
	{
		Math::Vector3 Position;		// world
		Math::Vector3 Velocity;		// world, already scaled by the inherited share
		uint32_t RibbonId = 0;
	};

	// A particle's values for drawing, evaluated once per frame for every renderer of its emitter
	struct Drawn
	{
		Math::Vector3 Position;		// world
		Math::Vector3 Velocity;		// world
		Math::Vector4 Color;
		Math::Vector2 Size;
		float Rotation = 0.0f;
		float Frame = 0.0f;
		float CameraDistance = 0.0f;
		float ParticleAge = 0.0f;
		Math::Vector4 Dynamic = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
	};

	struct EmitterState
	{
		int Index = 0;				// in the asset's Emitters
		std::vector<Particle> Particles;
		bool Playing = false;
		bool Enabled = true;
		float Time = 0.0f;			// in the current loop, delay included
		int Loop = 0;
		float Duration = 1.0f;		// of this loop
		float Delay = 0.0f;			// of this loop
		uint32_t LoopSeed = 1;
		float SpawnCarry = 0.0f;
		float DistanceCarry = 0.0f;
		bool TrailStarted = false;	// Spawn Per Meter put a particle where the movement since Play began
		std::vector<bool> BurstDone;	// per module
		uint32_t SpawnCounter = 0;
		std::vector<Event> Spawned, Died, Collided;	// this step
		std::vector<ParticleRenderer::Batch> Batches;	// per renderer
		std::vector<std::string> BatchTextures;
		std::vector<Math::Vector3> SortCenters;	// per renderer, smoothed box center (UpdateDrawOrder)
		std::vector<Math::Vector3> SortExtents;	// smoothed box half size
		std::vector<bool> SortCenterValid;
	};

	void Rebuild();
	void StartLoop(EmitterState& state, bool first);
	void Step(float deltaTime);
	void StepEmitter(EmitterState& state, const Fx::Emitter& emitter, float deltaTime, const Math::Vector3& position, const Math::Vector3& moved);
	void Spawn(EmitterState& state, const Fx::Emitter& emitter, int count, const Math::Vector3& fromPosition, float spreadTime, const SpawnOrigin* origin = nullptr);
	// Spawn From Emitter modules, after every emitter stepped
	void SpawnFromEvents(float deltaTime);
	int FindEmitter(const std::string& name) const;
	Math::Vector3 WorldPosition(const EmitterState& state, const Particle& particle) const;
	Math::Vector3 WorldVelocity(const EmitterState& state, const Particle& particle) const;
	void BuildBatches();
	Fx::Context EmitterContext(const EmitterState& state) const;
	uint32_t NextSeed();

	std::string m_effectName;
	std::shared_ptr<EffectAsset> m_asset;
	uint32_t m_assetVersion = 0;
	std::vector<EmitterState> m_emitters;
	std::vector<Light> m_lights;		// Light Renderers, drawn this frame
	// Blended batches' draw order (emitter * 16 + renderer), kept from frame to frame (UpdateDrawOrder)
	std::vector<int> m_drawOrder;
	void UpdateDrawOrder(const Math::Vector3& camera);
	uint32_t m_stepCounter = 0;

	std::unordered_map<std::string, Math::Vector4> m_overrides;		// saved: values that differ from the asset's
	std::unordered_map<std::string, Math::Vector4> m_parameters;	// running: asset defaults + overrides + scripts
	std::unordered_map<std::string, Math::Vector4> m_initialOverrides;

	bool m_playOnStart = true;
	bool m_previewInEditor = true;
	bool m_autoDestroy = false;

	uint32_t m_seedCounter = 0x9E3779B9u;
	bool m_hasLastPosition = false;
	bool m_stopAfterStep = false;	// Stop() after the object moved: the next step spawns along the path, then stops
	Math::Vector3 m_lastPosition;
	Math::Vector3 m_emitterVelocity;
	float m_lifeTime = 0.0f;		// since play, drives the noise fields
	bool m_updatedThisFrame = false;
	bool m_simulationStarted = false;
	bool m_hasPlayed = false;
	float m_previewRestart = 1.0f;
	bool m_previewPaused = false;
	float m_previewSpeed = 1.0f;
	PreviewMotion m_previewMotion = PreviewMotion::None;
	float m_previewMotionRadius = 1.5f;		// meters
	float m_previewMotionSpeed = 3.0f;		// meters per second
	float m_previewMotionHeight = 1.0f;		// meters above the object's position
	float m_previewMotionTime = 0.0f;		// last applied, a smaller time is a restart
	Math::Matrix m_previewCenter;			// the object's matrix when the motion was turned on
};
