#include "RopeComponent.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "MeshComponent.h"
#include "RigidbodyComponent.h"
#include "CompoundBodyComponent.h"
#include "VehicleComponent.h"
#include "PhysXManager.h"
#include "iPhysics.h"
#include "iRender.h"
#include "Logger.h"
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#endif
#include <algorithm>
#include <cmath>

using namespace physx;

namespace
{
	const int MaxSegments = 64;
	const float VisualStep = 1.0f / 120.0f;   // the drawn rope's step (frames are cut into steps of at most this)
	const int VisualIterations = 30;          // length constraint passes per step
	const float StaticFriction = 0.6f;        // ground friction (position based): holds on slopes up to atan(0.6) = 31 degrees
	const float SlidingFriction = 0.4f;
	// Slow movement is damped hard (on top of Damping): the last centimetres of a swing otherwise went on for many
	// seconds as tiny wobbles (each position correction turns into a little speed), the rope never came to rest
	const float SlowSpeed = 0.3f;             // m/s
	const float SlowDamping = 8.0f;           // 1/s
	const float RestMotion = 5.0e-4f;         // m a frame: less than this for RestTime (points and ends) = at rest
	const float RestTime = 0.5f;
	const float TargetDeadband = 0.003f;     // m: a tied end moving less than this from where the rope last took it is ignored

	PxVec3 ToPx(const Math::Vector3& v) { return PxVec3(v.x, v.y, v.z); }
	Math::Vector3 FromPx(const PxVec3& v) { return Math::Vector3(v.x, v.y, v.z); }

	Json::Array ToJson(const Math::Vector3& v) { return Json::Array{ v.x, v.y, v.z }; }
	Json::Array ToJson(const Math::Vector4& v) { return Json::Array{ v.x, v.y, v.z, v.w }; }
}

RopeComponent::RopeComponent(GameObject* owner)
	: Component(owner)
{
}

RopeComponent::RopeComponent(GameObject* owner, RopeComponent* other)
	: Component(owner), m_settings(other->m_settings)
{
}

RopeComponent::~RopeComponent()
{
	ReleaseTether();
}

PxRigidActor* RopeComponent::FindBody(GameObject* object, GameObject** bodyOwner)
{
	if (bodyOwner)
	{
		*bodyOwner = nullptr;
	}
	if (object == nullptr || !object->IsActive())
	{
		return nullptr;
	}
	for (GameObject* current = object; current; current = current->GetParent())
	{
		PxRigidActor* actor = nullptr;
		if (auto mesh = current->GetComponentOfType<MeshComponent>())
		{
			if (!mesh->IsTrigger() && mesh->GetActor())
			{
				actor = mesh->GetActor();
			}
		}
		if (actor == nullptr)
		{
			if (auto rigidbody = current->GetComponentOfType<RigidbodyComponent>())
			{
				actor = rigidbody->GetActor();
			}
		}
		if (actor == nullptr)
		{
			if (auto compound = current->GetComponentOfType<CompoundBodyComponent>())
			{
				actor = compound->GetActor();
			}
		}
		if (actor == nullptr)
		{
			if (auto vehicle = current->GetComponentOfType<VehicleComponent>())
			{
				actor = vehicle->GetActor();
			}
		}
		if (actor)
		{
			if (bodyOwner)
			{
				*bodyOwner = current;
			}
			return actor;
		}
	}
	return nullptr;
}

bool RopeComponent::IsFree(PxRigidActor* actor)
{
	PxRigidDynamic* body = actor ? actor->is<PxRigidDynamic>() : nullptr;
	return body && !(body->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC);
}

Math::Vector3 RopeComponent::AttachPoint(GameObject* object, const Math::Vector3& offset)
{
	const Math::Matrix& world = object->GetWorldMatrix();
	const Math::Vector3 scale = world.GetScale();
	const PxTransform pose = PhysXManager::MatrixToPxTransform(world);
	return FromPx(pose.transform(PxVec3(offset.x * scale.x, offset.y * scale.y, offset.z * scale.z)));
}

Math::Vector3 RopeComponent::LocalOffset(GameObject* object, const Math::Vector3& world)
{
	const Math::Matrix& matrix = object->GetWorldMatrix();
	const Math::Vector3 scale = matrix.GetScale();
	const PxVec3 local = PhysXManager::MatrixToPxTransform(matrix).transformInv(ToPx(world));
	auto divide = [](float value, float by) { return std::fabs(by) > 1.0e-6f ? value / by : 0.0f; };
	return Math::Vector3(divide(local.x, scale.x), divide(local.y, scale.y), divide(local.z, scale.z));
}

Math::Vector3 RopeComponent::GetLayDirection() const
{
	// Rows of the world matrix are the object's axes (row vectors): row 1 is its up
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	PxVec3 down(-world.data[1][0], -world.data[1][1], -world.data[1][2]);
	return FromPx(down.magnitude() > 1.0e-6f ? down.getNormalized() : PxVec3(0.0f, -1.0f, 0.0f));
}

Math::Vector3 RopeComponent::GetHandleWorld(int handle) const
{
	const Math::Vector3 start = AttachPoint(m_owner, m_settings.StartOffset);
	if (handle != HandleEnd)
	{
		return start;
	}
	if (GameObject* end = FindEndObject())
	{
		return AttachPoint(end, m_settings.EndOffset);
	}
	return FromPx(ToPx(start) + ToPx(GetLayDirection()) * std::max(m_settings.Length, 0.01f));
}

void RopeComponent::SetHandleWorld(int handle, const Math::Vector3& position)
{
	if (handle == HandleStart)
	{
		m_settings.StartOffset = LocalOffset(m_owner, position);
	}
	else if (handle == HandleEnd)
	{
		if (GameObject* end = FindEndObject())
		{
			m_settings.EndOffset = LocalOffset(end, position);
		}
		else
		{
			// The free end slides along the lay direction: rotate the object to turn the rope
			const PxVec3 start = ToPx(AttachPoint(m_owner, m_settings.StartOffset));
			m_settings.Length = std::max((ToPx(position) - start).dot(ToPx(GetLayDirection())), 0.05f);
		}
	}
}

GameObject* RopeComponent::FindEndObject() const
{
	if (m_settings.EndObject.empty())
	{
		return nullptr;
	}
	GameObject* object = ObjectManager::GetInstance()->FindGameObject(m_settings.EndObject);
	return object && object != m_owner && object->IsActive() ? object : nullptr;
}

std::vector<Math::Vector3> RopeComponent::ComputePath(const Math::Vector3& start, const Math::Vector3* end) const
{
	const int segments = std::clamp(m_settings.Segments, 2, MaxSegments);
	const PxVec3 a = ToPx(start);
	float length = m_settings.Length;
	// Polyline of the resting shape: along the down axis, straight to the end, or a V hanging between the ends
	std::vector<PxVec3> corners{ a };
	if (end)
	{
		const PxVec3 b = ToPx(*end);
		const float gap = (b - a).magnitude();
		// 0 = the gap; shorter than the gap is made as long as the gap (Build warns)
		if (length < gap)
		{
			length = gap;
		}
		if (length > gap + 1.0e-3f)
		{
			// Sag sideways from the line, downwards as much as the line allows
			const PxVec3 along = gap > 1.0e-4f ? (b - a) / gap : PxVec3(0.0f, -1.0f, 0.0f);
			PxVec3 down = PxVec3(0.0f, -1.0f, 0.0f) + along * along.y; // gravity without its part along the line
			if (down.magnitude() < 1.0e-3f)
			{
				down = PxVec3(1.0f, 0.0f, 0.0f) - along * along.x;
			}
			down.normalize();
			const float half = 0.5f * length, halfGap = 0.5f * gap;
			corners.push_back((a + b) * 0.5f + down * std::sqrt(std::max(half * half - halfGap * halfGap, 0.0f)));
		}
		corners.push_back(b);
	}
	else
	{
		// Along the object's down axis: its rotation decides how the rope starts out
		corners.push_back(a + ToPx(GetLayDirection()) * std::max(length, 0.01f));
	}

	// Points at equal distances along the polyline
	float total = 0.0f;
	for (size_t i = 1; i < corners.size(); i++)
	{
		total += (corners[i] - corners[i - 1]).magnitude();
	}
	std::vector<Math::Vector3> points;
	points.reserve(segments + 1);
	for (int i = 0; i <= segments; i++)
	{
		float distance = total * static_cast<float>(i) / segments;
		size_t piece = 1;
		for (; piece + 1 < corners.size(); piece++)
		{
			const float pieceLength = (corners[piece] - corners[piece - 1]).magnitude();
			if (distance <= pieceLength)
			{
				break;
			}
			distance -= pieceLength;
		}
		const PxVec3 from = corners[piece - 1], to = corners[piece];
		const float pieceLength = std::max((to - from).magnitude(), 1.0e-6f);
		points.push_back(FromPx(from + (to - from) * std::min(distance / pieceLength, 1.0f)));
	}
	return points;
}

void RopeComponent::Start()
{
	m_started = true;
	// Built on the first Update: the bodies the ends are tied to are made in their components' Start, which may come
	// after this one
}

void RopeComponent::Build()
{
	Release();
	GameObject* endObject = FindEndObject();
	if (!m_settings.EndObject.empty() && endObject == nullptr)
	{
		Logger::Warning("Rope {}: End Object \"{}\" wasn't found (or is disabled), the rope hangs free", m_owner->GetName(), m_settings.EndObject);
	}
	const Math::Vector3 start = AttachPoint(m_owner, m_settings.StartOffset);
	Math::Vector3 end;
	if (endObject)
	{
		end = AttachPoint(endObject, m_settings.EndOffset);
	}
	m_length = std::max(m_settings.Length, 0.01f);
	if (endObject)
	{
		const float gap = (end - start).Length();
		if (m_settings.Length > 0.0f && m_settings.Length < gap)
		{
			Logger::Warning("Rope {}: Length {} m is shorter than the {} m between its ends, it is made {} m long", m_owner->GetName(), m_settings.Length, gap, gap);
		}
		m_length = std::max(m_settings.Length > 0.0f ? std::max(m_settings.Length, gap) : gap, 0.01f);
	}
	m_points = ComputePath(start, endObject ? &end : nullptr);
	m_previous = m_points;
	m_contacts.assign(m_points.size(), Contact());
	m_hasLastTargets = false;
	m_resting = false;
	m_stillTime = 0.0f;

	// The ends from the settings: the start held by this object (Attach Start), the end by End Object
	m_ends[0] = End();
	m_ends[1] = End();
	if (m_settings.AttachStart)
	{
		m_ends[0].Attached = true;
		m_ends[0].Object = m_owner;
		m_ends[0].Offset = m_settings.StartOffset;
		RefreshBody(0);
	}
	if (endObject)
	{
		m_ends[1].Attached = true;
		m_ends[1].Object = endObject;
		m_ends[1].Offset = m_settings.EndOffset;
		RefreshBody(1);
	}
	m_built = true;
	UpdateTether();
}

void RopeComponent::RefreshBody(int which)
{
	End& end = m_ends[which];
	end.Body = end.Attached && end.Object ? FindBody(end.Object, &end.BodyOwner) : nullptr;
	if (end.Body == nullptr)
	{
		end.BodyOwner = nullptr;
	}
}

Math::Vector3 RopeComponent::TargetPoint(const End& end) const
{
	return end.Object ? AttachPoint(end.Object, end.Offset) : end.Offset;
}

void RopeComponent::ReleaseTether()
{
	if (!PhysXManager::IsShutDown())
	{
		if (m_tether)
		{
			m_tether->release();
		}
		if (m_tetherStop)
		{
			m_tetherStop->release();
		}
	}
	m_tether = nullptr;
	m_tetherStop = nullptr;
	m_tetherBodies[0] = m_tetherBodies[1] = nullptr;
}

void RopeComponent::UpdateTether()
{
	// Only when both ends are tied and one of them is a free body: between two fixed ends nothing is pulled
	const bool wanted = m_built && m_ends[0].Attached && m_ends[1].Attached && m_ends[0].Body != m_ends[1].Body
		&& (IsFree(m_ends[0].Body) || IsFree(m_ends[1].Body));
	if (!wanted || PhysXManager::IsShutDown())
	{
		ReleaseTether();
		return;
	}
	// The anchors in each body's frame, from the drawn matrix of the object owning the body: the targets are drawn
	// (interpolated) positions too, mixing them with the physics pose moved the anchor on a driving vehicle every frame
	PxTransform frames[2];
	for (int which = 0; which < 2; which++)
	{
		const End& end = m_ends[which];
		const PxVec3 target = ToPx(TargetPoint(end));
		frames[which] = end.Body && end.BodyOwner ? PxTransform(PhysXManager::MatrixToPxTransform(end.BodyOwner->GetWorldMatrix()).transformInv(target)) : PxTransform(target);
	}
	if (m_tether && m_tetherBodies[0] == m_ends[0].Body && m_tetherBodies[1] == m_ends[1].Body)
	{
		for (PxDistanceJoint* joint : { m_tether, m_tetherStop })
		{
			if (joint)
			{
				joint->setLocalPose(PxJointActorIndex::eACTOR0, frames[0]);
				joint->setLocalPose(PxJointActorIndex::eACTOR1, frames[1]);
			}
		}
		return;
	}
	ReleaseTether();
	PxPhysics* physics = PhysXManager::GetInstance()->GetPhysics();
	auto make = [&](float maxDistance)
	{
		PxDistanceJoint* joint = PxDistanceJointCreate(*physics, m_ends[0].Body, frames[0], m_ends[1].Body, frames[1]);
		if (joint)
		{
			joint->setMaxDistance(maxDistance);
			joint->setDistanceJointFlag(PxDistanceJointFlag::eMAX_DISTANCE_ENABLED, true);
			joint->setDistanceJointFlag(PxDistanceJointFlag::eMIN_DISTANCE_ENABLED, false);
			// Active right at its length (the default waits 25 cm past it), and the two bodies still collide (a towed
			// box runs into the vehicle)
			joint->setTolerance(0.001f);
			joint->setConstraintFlag(PxConstraintFlag::eCOLLISION_ENABLED, true);
		}
		return joint;
	};
	m_tether = make(m_length);
	if (m_tether && m_settings.Elastic)
	{
		// The stretch is this spring past the rope's length. Damping: StretchDamping as the ratio of the two ends on it
		// (their reduced mass, a fixed end counts as endless)
		auto mass = [](PxRigidActor* actor) { return IsFree(actor) ? static_cast<PxRigidDynamic*>(actor)->getMass() : 0.0f; };
		const float mass0 = mass(m_ends[0].Body), mass1 = mass(m_ends[1].Body);
		const float reduced = mass0 > 0.0f && mass1 > 0.0f ? mass0 * mass1 / (mass0 + mass1) : std::max(mass0, mass1);
		const float stiffness = std::max(m_settings.Stiffness, 1.0f);
		m_tether->setDistanceJointFlag(PxDistanceJointFlag::eSPRING_ENABLED, true);
		m_tether->setStiffness(stiffness);
		m_tether->setDamping(2.0f * std::clamp(m_settings.StretchDamping, 0.0f, 2.0f) * std::sqrt(stiffness * reduced));
		m_tetherStop = make(m_length * (1.0f + std::max(m_settings.MaxStretch, 0.0f)));
	}
	m_tetherBodies[0] = m_ends[0].Body;
	m_tetherBodies[1] = m_ends[1].Body;
	for (PxRigidActor* actor : m_tetherBodies)
	{
		if (IsFree(actor))
		{
			static_cast<PxRigidDynamic*>(actor)->wakeUp();
		}
	}
	if (m_tether == nullptr)
	{
		Logger::Warning("Rope {}: PhysX couldn't create the joint between its ends", m_owner->GetName());
	}
}

void RopeComponent::Release()
{
	ReleaseTether();
	m_points.clear();
	m_previous.clear();
	m_hasLastTargets = false;
	m_built = false;
}

void RopeComponent::Reset()
{
	Release();
	m_ends[0] = End();
	m_ends[1] = End();
	m_pending.clear();
	m_started = false;
}

void RopeComponent::Rebuild()
{
	Release();
	m_pending.clear();
}

void RopeComponent::OnActiveChanged(bool active)
{
	// Disabled: the rope goes away; enabled again it is rebuilt in its resting shape by Update
	if (!active)
	{
		Release();
	}
}

void RopeComponent::Attach(int which, GameObject* object, const Math::Vector3* worldPoint)
{
	if (which != HandleStart && which != HandleEnd)
	{
		return;
	}
	PendingAttachment pending;
	pending.Which = which;
	pending.Attach = true;
	pending.Object = object;
	pending.HasPoint = worldPoint != nullptr;
	if (worldPoint)
	{
		pending.Point = *worldPoint;
	}
	if (m_built)
	{
		ApplyAttachment(pending);
	}
	else
	{
		m_pending.push_back(pending);
	}
}

void RopeComponent::Detach(int which)
{
	if (which != HandleStart && which != HandleEnd)
	{
		return;
	}
	PendingAttachment pending;
	pending.Which = which;
	pending.Attach = false;
	if (m_built)
	{
		ApplyAttachment(pending);
	}
	else
	{
		m_pending.push_back(pending);
	}
}

void RopeComponent::ApplyAttachment(const PendingAttachment& pending)
{
	m_resting = false;
	m_stillTime = 0.0f;
	End& end = m_ends[pending.Which];
	if (!pending.Attach)
	{
		end = End();
		UpdateTether();
		return;
	}
	if (pending.Object && (!ObjectManager::GetInstance()->IsAlive(pending.Object) || !pending.Object->IsActive()))
	{
		Logger::Warning("Rope {}: the object to tie its {} to is gone or disabled", m_owner->GetName(), pending.Which == 0 ? "start" : "end");
		return;
	}
	// Without a point: where the drawn rope's end is now
	const Math::Vector3 point = pending.HasPoint ? pending.Point : (m_points.empty() ? GetHandleWorld(pending.Which) : (pending.Which == 0 ? m_points.front() : m_points.back()));
	end.Attached = true;
	end.Object = pending.Object;
	end.Offset = pending.Object ? LocalOffset(pending.Object, point) : point;
	RefreshBody(pending.Which);
	UpdateTether();
}

bool RopeComponent::IsAttached(int which) const
{
	if (which != HandleStart && which != HandleEnd)
	{
		return false;
	}
	for (auto it = m_pending.rbegin(); it != m_pending.rend(); ++it)
	{
		if (it->Which == which)
		{
			return it->Attach;
		}
	}
	if (m_built)
	{
		return m_ends[which].Attached;
	}
	// Not built yet: what the settings will make
	return which == HandleStart ? m_settings.AttachStart : FindEndObject() != nullptr;
}

GameObject* RopeComponent::GetAttachedObject(int which) const
{
	if (which != HandleStart && which != HandleEnd)
	{
		return nullptr;
	}
	for (auto it = m_pending.rbegin(); it != m_pending.rend(); ++it)
	{
		if (it->Which == which)
		{
			return it->Attach ? it->Object : nullptr;
		}
	}
	if (m_built)
	{
		return m_ends[which].Attached ? m_ends[which].Object : nullptr;
	}
	return which == HandleStart ? (m_settings.AttachStart ? m_owner : nullptr) : FindEndObject();
}

Math::Vector3 RopeComponent::GetEndPoint(int which) const
{
	if (m_points.empty())
	{
		return GetHandleWorld(which);
	}
	return which == HandleStart ? m_points.front() : m_points.back();
}

float RopeComponent::GetCurrentLength() const
{
	return m_built ? m_length : m_settings.Length;
}

float RopeComponent::GetStretchedLength() const
{
	if (m_points.size() < 2)
	{
		return GetCurrentLength();
	}
	float length = 0.0f;
	for (size_t i = 1; i < m_points.size(); i++)
	{
		length += (ToPx(m_points[i]) - ToPx(m_points[i - 1])).magnitude();
	}
	return length;
}

void RopeComponent::GetSegmentSpeeds(float& linear, float& angular) const
{
	linear = 0.0f;
	angular = 0.0f;
	for (size_t i = 0; i < m_points.size() && i < m_previous.size(); i++)
	{
		linear = std::max(linear, (ToPx(m_points[i]) - ToPx(m_previous[i])).magnitude() / std::max(m_lastStep, 1.0e-4f));
	}
}

void RopeComponent::Update(float deltaTime)
{
	if (!m_started || !m_owner->IsActive())
	{
		return;
	}
	if (!m_built)
	{
		Build();
	}
	// Attachments a script asked for before the rope was built
	if (!m_pending.empty())
	{
		const std::vector<PendingAttachment> pending = std::move(m_pending);
		m_pending.clear();
		for (const PendingAttachment& attachment : pending)
		{
			ApplyAttachment(attachment);
		}
	}
	// An object an end is tied to went away (destroyed, disabled): that end lets go. Its body changed (reset, physics
	// type changed, a vehicle's actor made at its Start): found again
	for (int which = 0; which < 2; which++)
	{
		End& end = m_ends[which];
		if (!end.Attached || end.Object == nullptr)
		{
			continue;
		}
		if (!ObjectManager::GetInstance()->IsAlive(end.Object) || !end.Object->IsActive())
		{
			end = End();
			continue;
		}
		RefreshBody(which);
	}
	// Before the physics steps: the tether's anchors where the ends are now
	UpdateTether();
}

void RopeComponent::LateUpdate(float deltaTime)
{
	// After the physics steps, from the drawn positions of what the rope is tied to
	if (m_built && m_owner->IsActive())
	{
		StepVisual(deltaTime);
	}
}

void RopeComponent::StepVisual(float deltaTime)
{
	const size_t count = m_points.size();
	if (count < 2)
	{
		return;
	}
	const float frameTime = std::clamp(deltaTime, 0.0f, 0.05f);
	if (frameTime <= 0.0f)
	{
		return;
	}
	if (m_previous.size() != count)
	{
		m_previous = m_points;
	}

	// The ends' targets
	bool pinned[2] = { m_ends[0].Attached, m_ends[1].Attached };
	PxVec3 targets[2];
	for (int which = 0; which < 2; which++)
	{
		targets[which] = pinned[which] ? ToPx(TargetPoint(m_ends[which])) : ToPx(which == 0 ? m_points.front() : m_points.back());
		// What the end is tied to shivers by fractions of a millimetre (a standing vehicle never sleeps, its drawn pose
		// moves a little every frame): that kept the points next to the ends twitching and the rope from coming to rest
		if (pinned[which] && m_hasLastTargets && (targets[which] - ToPx(m_lastTargets[which])).magnitude() < TargetDeadband)
		{
			targets[which] = ToPx(m_lastTargets[which]);
		}
	}
	const float reach = m_length * (m_settings.Elastic ? 1.0f + std::max(m_settings.MaxStretch, 0.0f) : 1.0f);
	if (pinned[0] && pinned[1] && !IsFree(m_ends[0].Body) && !IsFree(m_ends[1].Body))
	{
		// Two ends that nothing pulls (pinned, static, kinematic) moved further apart than the rope reaches: the drawn
		// rope stops at its length short of the far one
		const PxVec3 gap = targets[1] - targets[0];
		if (gap.magnitude() > reach)
		{
			targets[1] = targets[0] + gap.getNormalized() * (0.999f * reach);
		}
	}
	// At rest: stays as it is until an end moves
	float endMotion = 0.0f;
	if (m_hasLastTargets)
	{
		endMotion = std::max((targets[0] - ToPx(m_lastTargets[0])).magnitude(), (targets[1] - ToPx(m_lastTargets[1])).magnitude());
	}
	if (m_resting)
	{
		if (!m_hasLastTargets || !(pinned[0] || pinned[1]) || endMotion < RestMotion)
		{
			return;
		}
		m_resting = false;
		m_stillTime = 0.0f;
	}
	if (pinned[0] && !pinned[1] && m_hasLastTargets)
	{
		// A rope hanging from its start that jumped (teleported, moved by a script) comes along whole instead of swinging
		const PxVec3 jump = targets[0] - ToPx(m_lastTargets[0]);
		if (jump.magnitude() > std::max(0.5f, 0.25f * m_length))
		{
			for (size_t i = 0; i < count; i++)
			{
				m_points[i] = FromPx(ToPx(m_points[i]) + jump);
				m_previous[i] = FromPx(ToPx(m_previous[i]) + jump);
			}
			m_lastTargets[0] = FromPx(targets[0]);
		}
	}

	// Rest length of each piece: the rope's length, longer while an elastic rope is stretched between its ends
	float length = m_length;
	if (pinned[0] && pinned[1] && m_settings.Elastic)
	{
		length = std::clamp((targets[1] - targets[0]).magnitude(), m_length, reach);
	}
	const float rest = length / static_cast<float>(count - 1);
	const float radius = std::max(m_settings.Radius, 0.001f);
	const int steps = std::clamp(static_cast<int>(std::ceil(frameTime / VisualStep)), 1, 6);
	const float h = frameTime / static_cast<float>(steps);
	const float keep = std::max(0.0f, 1.0f - std::max(m_settings.Damping, 0.0f) * h);
	const PxVec3 gravity(0.0f, -9.81f * h * h, 0.0f);

	if (m_contacts.size() != count)
	{
		m_contacts.assign(count, Contact());
	}
	std::vector<PxVec3> points(count), previous(count), stepStart(count);
	for (size_t i = 0; i < count; i++)
	{
		points[i] = ToPx(m_points[i]);
		previous[i] = ToPx(m_previous[i]);
	}
	auto isPinned = [&](size_t i) { return (i == 0 && pinned[0]) || (i == count - 1 && pinned[1]); };
	for (int step = 0; step < steps; step++)
	{
		// Pinned ends move from last frame's target to this frame's over the steps
		const float t = static_cast<float>(step + 1) / static_cast<float>(steps);
		for (size_t i = 0; i < count; i++)
		{
			stepStart[i] = points[i];
			if (isPinned(i))
			{
				const int which = i == 0 ? 0 : 1;
				const PxVec3 from = m_hasLastTargets ? ToPx(m_lastTargets[which]) : targets[which];
				previous[i] = points[i];
				points[i] = from + (targets[which] - from) * t;
			}
			else
			{
				PxVec3 velocity = (points[i] - previous[i]) * keep;
				if (velocity.magnitude() < SlowSpeed * h)
				{
					velocity *= std::max(0.0f, 1.0f - SlowDamping * h);
				}
				previous[i] = points[i];
				points[i] += velocity + gravity;
			}
		}
		// Ground contacts (position based, as in Macklin et al.): the way each point went is cast against static geometry
		// for new contacts, a point already resting keeps its ground plane (lifted off past 3 x Radius)
		auto findContacts = [&]()
		{
			for (size_t i = 0; i < count; i++)
			{
				Contact& contact = m_contacts[i];
				if (isPinned(i))
				{
					contact.Valid = false;
					continue;
				}
				const PxVec3 move = points[i] - stepStart[i];
				const float distance = move.magnitude();
				if (distance > 1.0e-6f)
				{
					const Physics::RaycastHit hit = Physics::RaycastStatic(FromPx(stepStart[i]), FromPx(move / distance), distance + radius);
					if (hit.hasHit)
					{
						contact.Valid = true;
						contact.Point = hit.position;
						contact.Normal = hit.normal;
					}
				}
				if (contact.Valid)
				{
					// Lifted off past 3 x Radius, or slid away from where it touched: a plane is endless, kept further than
					// that a tree trunk's side stood in the way as an invisible wall and the drawn rope behind a turning
					// vehicle stretched to twice its length. A point lying on the ground finds the ground again every step
					const PxVec3 offset = points[i] - ToPx(contact.Point);
					const PxVec3 normal = ToPx(contact.Normal);
					const float height = offset.dot(normal);
					if (height > 3.0f * radius || (offset - normal * height).magnitude() > std::max(5.0f * radius, 0.1f))
					{
						contact.Valid = false;
					}
				}
			}
		};
		findContacts();
		// Pieces no longer than their rest length and points at least Radius off their ground plane, solved together in
		// the same passes so a step ends with both met (solved one after the other they handed the error back and forth).
		// Lengths are only pulled, never pushed: a rope doesn't resist being bunched up, and pushing crumpled pieces apart
		// stood a dropped rope up in a zig-zag
		// How hard each point is pressed into the ground this step: how far its own movement took it below Radius, before
		// the passes (summing the passes' corrections instead counted a dragged rope as pressed in hard, friction held it
		// back and the drawn rope stretched to twice its length behind a vehicle)
		std::vector<float> pressed(count, 0.0f);
		for (size_t i = 0; i < count; i++)
		{
			if (m_contacts[i].Valid)
			{
				pressed[i] = std::max(0.0f, radius - (points[i] - ToPx(m_contacts[i].Point)).dot(ToPx(m_contacts[i].Normal)));
			}
		}
		for (int iteration = 0; iteration < VisualIterations; iteration++)
		{
			for (size_t i = 0; i + 1 < count; i++)
			{
				const float w0 = isPinned(i) ? 0.0f : 1.0f, w1 = isPinned(i + 1) ? 0.0f : 1.0f;
				if (w0 + w1 <= 0.0f)
				{
					continue;
				}
				const PxVec3 delta = points[i + 1] - points[i];
				const float distance = delta.magnitude();
				if (distance <= rest)
				{
					continue;
				}
				const PxVec3 correction = delta * ((distance - rest) / (distance * (w0 + w1)));
				points[i] += correction * w0;
				points[i + 1] -= correction * w1;
			}
			for (size_t i = 0; i < count; i++)
			{
				const Contact& contact = m_contacts[i];
				if (!contact.Valid)
				{
					continue;
				}
				const PxVec3 normal = ToPx(contact.Normal);
				const float height = (points[i] - ToPx(contact.Point)).dot(normal);
				if (height < radius)
				{
					points[i] += normal * (radius - height);
				}
			}
		}
		// Anything the lengths pulled through the ground in the passes
		findContacts();
		// Friction once per step: sideways movement undone while it is small for how hard the point was pressed into the
		// ground (static), reduced otherwise (sliding). A resting rope then stays put on slopes up to atan(StaticFriction)
		for (size_t i = 0; i < count; i++)
		{
			const Contact& contact = m_contacts[i];
			if (!contact.Valid)
			{
				continue;
			}
			const PxVec3 normal = ToPx(contact.Normal);
			const float height = (points[i] - ToPx(contact.Point)).dot(normal);
			if (height < radius)
			{
				points[i] += normal * (radius - height);
			}
			if (pressed[i] <= 0.0f)
			{
				continue;
			}
			const PxVec3 step = points[i] - stepStart[i];
			const PxVec3 sideways = step - normal * step.dot(normal);
			const float slide = sideways.magnitude();
			if (slide < StaticFriction * pressed[i] + 1.0e-6f)
			{
				points[i] -= sideways;
			}
			else
			{
				points[i] -= sideways * std::min(SlidingFriction * pressed[i] / slide, 1.0f);
			}
		}
	}
	float pointMotion = 0.0f;
	for (size_t i = 0; i < count; i++)
	{
		pointMotion = std::max(pointMotion, (points[i] - ToPx(m_points[i])).magnitude());
		m_points[i] = FromPx(points[i]);
		m_previous[i] = FromPx(previous[i]);
	}
	m_stillTime = pointMotion < RestMotion && endMotion < RestMotion ? m_stillTime + frameTime : 0.0f;
	if (m_stillTime > RestTime)
	{
		m_resting = true;
		m_previous = m_points;
	}
	m_lastStep = h;
	m_lastTargets[0] = FromPx(targets[0]);
	m_lastTargets[1] = FromPx(targets[1]);
	m_hasLastTargets = true;
}

void RopeComponent::Render()
{
	for (size_t i = 1; i < m_points.size(); i++)
	{
		Render::DrawLine(m_points[i - 1], m_points[i], m_settings.Color);
	}
}

Json::Object RopeComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Length", m_settings.Length);
	object.emplace("Segments", m_settings.Segments);
	object.emplace("Radius", m_settings.Radius);
	object.emplace("Damping", m_settings.Damping);
	object.emplace("AttachStart", m_settings.AttachStart);
	object.emplace("Elastic", m_settings.Elastic);
	object.emplace("Stiffness", m_settings.Stiffness);
	object.emplace("MaxStretch", m_settings.MaxStretch);
	object.emplace("StretchDamping", m_settings.StretchDamping);
	object.emplace("EndObject", m_settings.EndObject);
	object.emplace("StartOffset", ToJson(m_settings.StartOffset));
	object.emplace("EndOffset", ToJson(m_settings.EndOffset));
	object.emplace("Color", ToJson(m_settings.Color));
	return object;
}

void RopeComponent::LoadComponent(const rapidjson::Value& object)
{
	auto number = [&](const char* name, float& value)
	{
		if (object.HasMember(name) && object[name].IsNumber()) value = object[name].GetFloat();
	};
	auto flag = [&](const char* name, bool& value)
	{
		if (object.HasMember(name) && object[name].IsBool()) value = object[name].GetBool();
	};
	auto vector = [&](const char* name, float* values, unsigned count)
	{
		if (object.HasMember(name) && object[name].IsArray() && object[name].Size() >= count)
		{
			for (unsigned i = 0; i < count; i++)
			{
				if (object[name][i].IsNumber()) values[i] = object[name][i].GetFloat();
			}
		}
	};
	number("Length", m_settings.Length);
	number("Radius", m_settings.Radius);
	number("Damping", m_settings.Damping);
	if (object.HasMember("Segments") && object["Segments"].IsInt())
	{
		m_settings.Segments = object["Segments"].GetInt();
	}
	flag("AttachStart", m_settings.AttachStart);
	flag("Elastic", m_settings.Elastic);
	number("Stiffness", m_settings.Stiffness);
	number("MaxStretch", m_settings.MaxStretch);
	number("StretchDamping", m_settings.StretchDamping);
	if (object.HasMember("EndObject") && object["EndObject"].IsString())
	{
		m_settings.EndObject = object["EndObject"].GetString();
	}
	vector("StartOffset", &m_settings.StartOffset.x, 3);
	vector("EndOffset", &m_settings.EndOffset.x, 3);
	vector("Color", &m_settings.Color.x, 4);
}

#ifdef EDITOR
void RopeComponent::DrawGizmos(bool selected)
{
	// While playing Render draws the rope; before that its resting shape
	if (m_built)
	{
		return;
	}
	GameObject* end = FindEndObject();
	Math::Vector3 endPoint;
	if (end)
	{
		endPoint = AttachPoint(end, m_settings.EndOffset);
	}
	const std::vector<Math::Vector3> points = ComputePath(AttachPoint(m_owner, m_settings.StartOffset), end ? &endPoint : nullptr);
	Math::Vector4 color = m_settings.Color;
	color.w = selected ? 1.0f : 0.5f;
	for (size_t i = 1; i < points.size(); i++)
	{
		Render::DrawLine(points[i - 1], points[i], color);
	}
	if (selected)
	{
		// Start green (faint when it isn't attached), end red when tied, the gizmo's end bigger and yellow
		const Math::Vector4 edited(1.0f, 0.85f, 0.2f, 1.0f);
		const bool startEdited = m_editedHandle == HandleStart, endEdited = m_editedHandle == HandleEnd;
		Render::DrawWireSphere(points.front(), startEdited ? 0.08f : 0.05f, startEdited ? edited : m_settings.AttachStart ? Math::Vector4(0.3f, 1.0f, 0.3f, 1.0f) : Math::Vector4(0.3f, 1.0f, 0.3f, 0.4f));
		Render::DrawWireSphere(points.back(), endEdited ? 0.08f : 0.05f, endEdited ? edited : end ? Math::Vector4(1.0f, 0.4f, 0.3f, 1.0f) : Math::Vector4(0.8f, 0.8f, 0.8f, 0.6f));
	}
}

void RopeComponent::ComponentEditor()
{
	ImGui::TextWrapped("A rope from this object (+ Start Offset), laid out along the object's down axis (rotate the object to lay it "
		"another way) or tied to End Object. The rope's length holds the two ends together (a joint between them); the rope you see "
		"hangs and lies on the ground but doesn't push things.");
	// The viewport gizmo moves an end while one of these is on (ObjectSelector::HandleSelectedBone)
	for (int handle : { static_cast<int>(HandleStart), static_cast<int>(HandleEnd) })
	{
		bool editing = m_editedHandle == handle;
		if (handle == HandleEnd)
		{
			ImGui::SameLine();
		}
		if (ImGui::Checkbox(handle == HandleStart ? "Move Start" : "Move End", &editing))
		{
			m_editedHandle = editing ? handle : HandleNone;
		}
		ImGui::SetItemTooltip("%s", handle == HandleStart ? "The viewport gizmo moves the rope's start (Start Offset)"
			: "The viewport gizmo moves the rope's end: End Offset, or without an End Object its Length along the down axis");
	}
	ImGui::Checkbox("Attach Start", &m_settings.AttachStart);
	ImGui::SetItemTooltip("Off: nothing holds the start. Without an End Object the rope is loose: it falls and lies where it lands");
	ImGui::DragFloat("Length", &m_settings.Length, 0.05f, 0.0f, 200.0f, "%.2f m");
	ImGui::SetItemTooltip("0 with an End Object: the distance between the ends. Longer than that: it sags");
	ImGui::SliderInt("Segments", &m_settings.Segments, 2, MaxSegments);
	ImGui::SetItemTooltip("Points of the drawn rope: more bend more smoothly");
	ImGui::DragFloat("Radius", &m_settings.Radius, 0.001f, 0.001f, 1.0f, "%.3f m");
	ImGui::SetItemTooltip("How far the drawn rope stays off the ground and other static geometry");
	ImGui::DragFloat("Damping", &m_settings.Damping, 0.01f, 0.0f, 10.0f, "%.2f");
	ImGui::SetItemTooltip("How quickly the drawn rope stops swinging");
	ImGui::Checkbox("Elastic", &m_settings.Elastic);
	ImGui::SetItemTooltip("It stretches past its length like a bungee cord, up to Max Stretch");
	if (m_settings.Elastic)
	{
		ImGui::DragFloat("Stiffness", &m_settings.Stiffness, 5.0f, 1.0f, 1.0e6f, "%.0f N/m");
		ImGui::SetItemTooltip("Newtons per meter it is stretched. A 10 kg weight stretches it 98 / Stiffness m");
		float stretchPercent = m_settings.MaxStretch * 100.0f;
		if (ImGui::DragFloat("Max Stretch", &stretchPercent, 0.5f, 0.0f, 500.0f, "%.0f %%"))
		{
			m_settings.MaxStretch = stretchPercent / 100.0f;
		}
		ImGui::SetItemTooltip("The most it stretches, share of its length. There it stops like a rope that can't stretch");
		ImGui::DragFloat("Stretch Damping", &m_settings.StretchDamping, 0.01f, 0.0f, 2.0f, "%.2f");
		ImGui::SetItemTooltip("0 = bounces on and on, 1 = settles without bouncing");
	}
	char buffer[256] = {};
	m_settings.EndObject.copy(buffer, sizeof(buffer) - 1);
	if (ImGui::InputText("End Object", buffer, sizeof(buffer)))
	{
		m_settings.EndObject = buffer;
	}
	ImGui::SetItemTooltip("Name of the object the far end is tied to, empty = the end hangs free");
	if (!m_settings.EndObject.empty() && FindEndObject() == nullptr)
	{
		ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "No enabled object named \"%s\"", m_settings.EndObject.c_str());
	}
	ImGui::DragFloat3("Start Offset", &m_settings.StartOffset.x, 0.01f);
	ImGui::SetItemTooltip("Where the rope starts, local to this object");
	ImGui::DragFloat3("End Offset", &m_settings.EndOffset.x, 0.01f);
	ImGui::SetItemTooltip("Where the rope ends, local to End Object");
	ImGui::ColorEdit4("Color", &m_settings.Color.x);
}
#endif // EDITOR
