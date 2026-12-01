#include "GrabberComponent.h"
#include "GrabbableComponent.h"
#include "GameObject.h"
#include "PhysXManager.h"
#include "InputManager.h"
#include "iRender.h"
#include "Logger.h"
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#endif
#include <algorithm>
#include <cmath>

using namespace physx;

std::vector<GrabberComponent*> GrabberComponent::s_all;

namespace
{
	const float DegToRad = 3.14159265f / 180.0f;
	const float DriveVelocitySign = 1.0f;

	PxVec3 ToPx(const Math::Vector3& v) { return PxVec3(v.x, v.y, v.z); }

	// The grabber's position, view direction and heading (a rotation about +y turning +z onto its horizontal forward,
	// from its right axis: stays steady looking straight up or down)
	void GetView(GameObject* owner, PxVec3& position, PxVec3& forward, PxQuat& heading)
	{
		const Math::Matrix& view = owner->GetWorldMatrix();
		position = ToPx(view.GetPosition());
		forward = ToPx(view.GetFront());
		if (forward.magnitudeSquared() < 1.0e-12f)
		{
			forward = PxVec3(0.0f, 0.0f, 1.0f);
		}
		forward.normalize();
		float yaw = std::atan2(forward.x, forward.z);
		// The engine is left-handed: +x is right, GetLeft is -x. A rotation by yaw about +y takes +x to (cos, 0, -sin)
		const Math::Vector3 right = view.GetLeft() * -1.0f;
		if (right.x * right.x + right.z * right.z > 1.0e-6f * right.LengthSquared())
		{
			yaw = std::atan2(-right.z, right.x);
		}
		heading = PxQuat(yaw, PxVec3(0.0f, 1.0f, 0.0f));
	}

	// View rays skip the grabber's own hierarchy (the player's capsule surrounds the camera), triggers and query-less shapes
	class GrabRayFilter : public PxQueryFilterCallback
	{
	public:
		explicit GrabRayFilter(GameObject* self) : m_root(self ? self->GetRootGameObject() : nullptr) {}
		PxQueryHitType::Enum preFilter(const PxFilterData& filterData, const PxShape* shape, const PxRigidActor* actor, PxHitFlags&) override
		{
			if ((shape->getQueryFilterData().word0 & filterData.word0) == 0 || (shape->getFlags() & PxShapeFlag::eTRIGGER_SHAPE))
			{
				return PxQueryHitType::eNONE;
			}
			GameObject* owner = static_cast<GameObject*>(actor->userData);
			if (owner && m_root && owner->GetRootGameObject() == m_root)
			{
				return PxQueryHitType::eNONE;
			}
			return PxQueryHitType::eBLOCK;
		}
		PxQueryHitType::Enum postFilter(const PxFilterData&, const PxQueryHit&, const PxShape*, const PxRigidActor*) override
		{
			return PxQueryHitType::eBLOCK;
		}
	private:
		GameObject* m_root;
	};
}

GrabberComponent::GrabberComponent(GameObject* owner) : Component(owner)
{
	s_all.push_back(this);
}

GrabberComponent::GrabberComponent(GameObject* owner, GrabberComponent* other) : Component(owner)
{
	m_settings = other->m_settings;
	s_all.push_back(this);
}

GrabberComponent::~GrabberComponent()
{
	Release();
	s_all.erase(std::remove(s_all.begin(), s_all.end(), this), s_all.end());
}

float GrabberComponent::ClampHoldDistance(float distance) const
{
	return std::clamp(distance, std::min(m_settings.MinHoldDistance, m_settings.MaxHoldDistance), std::max(m_settings.MinHoldDistance, m_settings.MaxHoldDistance));
}

GameObject* GrabberComponent::RaycastView(float* hitPoint) const
{
	if (PhysXManager::IsShutDown() || !m_owner->IsActive())
	{
		return nullptr;
	}
	PxVec3 position, forward;
	PxQuat heading;
	GetView(m_owner, position, forward, heading);
	PxQueryFilterData filterData;
	filterData.data.word0 = 1;
	filterData.flags |= PxQueryFlag::ePREFILTER;
	GrabRayFilter filter(m_owner);
	PxRaycastBuffer hit;
	PhysXManager::GetInstance()->GetScene()->raycast(position, forward, m_settings.Reach, hit, PxHitFlag::eDEFAULT, filterData, &filter);
	if (!hit.hasBlock || hit.block.actor == nullptr)
	{
		return nullptr;
	}
	GameObject* object = static_cast<GameObject*>(hit.block.actor->userData);
	if (object == nullptr)
	{
		return nullptr;
	}
	auto grabbable = object->GetComponentOfType<GrabbableComponent>();
	if (!grabbable || grabbable->GetBody() != hit.block.actor)
	{
		return nullptr;
	}
	if (hitPoint)
	{
		hitPoint[0] = hit.block.position.x;
		hitPoint[1] = hit.block.position.y;
		hitPoint[2] = hit.block.position.z;
	}
	return object;
}

GameObject* GrabberComponent::GetAimedObject() const
{
	return RaycastView(nullptr);
}

bool GrabberComponent::Grab()
{
	float point[3];
	GameObject* aimed = RaycastView(point);
	if (aimed == nullptr)
	{
		return false;
	}
	auto grabbable = aimed->GetComponentOfType<GrabbableComponent>();
	// Dragged by the point that was aimed at
	return grabbable && GrabBody(grabbable.get(), point);
}

bool GrabberComponent::Grab(GameObject* object)
{
	if (object == nullptr)
	{
		return false;
	}
	auto grabbable = object->GetComponentOfType<GrabbableComponent>();
	if (!grabbable)
	{
		return false;
	}
	// A drag starts slack at the point the view ray meets this body (where the player would have aimed); the center
	// of mass is off the view line, the spring would start stretched
	PxRigidDynamic* body = grabbable->GetBody();
	if (body && body->getMass() > m_settings.MaxMass && !PhysXManager::IsShutDown())
	{
		PxVec3 position, forward;
		PxQuat heading;
		GetView(m_owner, position, forward, heading);
		std::vector<PxShape*> shapes(body->getNbShapes());
		body->getShapes(shapes.data(), static_cast<PxU32>(shapes.size()));
		float nearest = PX_MAX_F32;
		PxVec3 point(0.0f);
		for (PxShape* shape : shapes)
		{
			PxRaycastHit hit;
			const PxTransform shapePose = PxShapeExt::getGlobalPose(*shape, *body);
			if (PxGeometryQuery::raycast(position, forward, shape->getGeometry(), shapePose, 1000.0f, PxHitFlag::ePOSITION, 1, &hit) > 0 && hit.distance < nearest)
			{
				nearest = hit.distance;
				point = hit.position;
			}
		}
		if (nearest < PX_MAX_F32)
		{
			const float grabPoint[3] = { point.x, point.y, point.z };
			return GrabBody(grabbable.get(), grabPoint);
		}
	}
	return GrabBody(grabbable.get());
}

bool GrabberComponent::CanGrab(GameObject* object) const
{
	auto grabbable = object ? object->GetComponentOfType<GrabbableComponent>() : nullptr;
	PxRigidDynamic* body = grabbable ? grabbable->GetBody() : nullptr;
	return body && object->IsActive() && m_owner->IsActive() && body->getMass() <= m_settings.MaxMass;
}

bool GrabberComponent::CanDrag(GameObject* object) const
{
	auto grabbable = object ? object->GetComponentOfType<GrabbableComponent>() : nullptr;
	PxRigidDynamic* body = grabbable ? grabbable->GetBody() : nullptr;
	return m_settings.AllowDrag && body && object->IsActive() && m_owner->IsActive() && body->getMass() > m_settings.MaxMass;
}

float GrabberComponent::GetMoveSpeedFactor() const
{
	if (m_joint == nullptr || m_body == nullptr)
	{
		return 1.0f;
	}
	if (m_dragging)
	{
		return std::clamp(m_settings.DragSpeed, 0.0f, 1.0f) * (1.0f - 0.5f * std::clamp(m_strain, 0.0f, 1.0f));
	}
	const float load = std::clamp(m_body->getMass() / std::max(m_settings.MaxMass, 0.01f), 0.0f, 1.0f);
	return 1.0f - (1.0f - std::clamp(m_settings.LiftSpeed, 0.0f, 1.0f)) * load;
}

bool GrabberComponent::GrabBody(GrabbableComponent* grabbable, const float* grabPoint)
{
	if (m_held == grabbable && m_joint)
	{
		return true;
	}
	PxRigidDynamic* body = grabbable->GetBody();
	const bool drag = body && body->getMass() > m_settings.MaxMass;
	if (body == nullptr || !grabbable->GetOwner()->IsActive() || !m_owner->IsActive() || (drag && !m_settings.AllowDrag))
	{
		return false;
	}
	Release();
	// Taken out of another grabber's hands
	if (grabbable->m_holder)
	{
		grabbable->m_holder->Release();
	}

	PxVec3 position, forward;
	PxQuat heading;
	GetView(m_owner, position, forward, heading);
	const PxTransform pose = body->getGlobalPose();
	const PxTransform centerOfMass = pose * body->getCMassLocalPose();

	if (drag)
	{
		// Too heavy to lift: a spring from the grabbed point (the view ray's hit, else the center of mass) to the hold
		// point. Nothing holds its rotation, so it pivots about that point like a log pulled by one end
		const PxVec3 attach = grabPoint ? PxVec3(grabPoint[0], grabPoint[1], grabPoint[2]) : centerOfMass.p;
		m_holdDistance = std::clamp((attach - position).dot(forward), 0.3f, std::max(m_settings.Reach, m_settings.MaxHoldDistance));
		PxD6Joint* joint = PxD6JointCreate(*PhysXManager::GetInstance()->GetPhysics(), nullptr, PxTransform(position + forward * m_holdDistance),
			body, PxTransform(pose.transformInv(attach)));
		if (joint == nullptr)
		{
			Logger::Warning("Grabber {}: could not create the drag joint", m_owner->GetName());
			return false;
		}
		for (PxD6Axis::Enum axis : { PxD6Axis::eX, PxD6Axis::eY, PxD6Axis::eZ, PxD6Axis::eTWIST, PxD6Axis::eSWING1, PxD6Axis::eSWING2 })
		{
			joint->setMotion(axis, PxD6Motion::eFREE);
		}
		const float k = std::max(m_settings.DragStiffness, 1.0f);
		const PxD6JointDrive spring(k, 2.0f * std::max(m_settings.DragDamping, 0.0f) * std::sqrt(k * body->getMass()), PX_MAX_F32);
		joint->setDrive(PxD6Drive::eX, spring);
		joint->setDrive(PxD6Drive::eY, spring);
		joint->setDrive(PxD6Drive::eZ, spring);
		joint->setDrivePosition(PxTransform(PxIdentity));
		joint->setDriveVelocity(PxVec3(0.0f), PxVec3(0.0f));
		m_joint = joint;
		m_body = body;
		m_held = grabbable;
		grabbable->m_holder = this;
		m_farTime = 0.0f;
		m_hasLastHoldPoint = false;
		m_holdSpeed = 0.0f;
		m_velocityShare = 1.0f;	// dragged bodies rub on the ground and don't overshoot, a trail would add to the strain
		m_rotating = false;
		m_dragging = true;
		m_strain = 0.0f;
		m_strainTime = 0.0f;
		body->wakeUp();
		return true;
	}
	m_dragging = false;
	// Held at the distance it was picked up from, its rotation kept relative to the grabber's heading
	m_holdDistance = ClampHoldDistance((centerOfMass.p - position).dot(forward));
	const PxQuat relative = (heading.getConjugate() * pose.q).getNormalized();
	m_relativeRotation[0] = relative.x;
	m_relativeRotation[1] = relative.y;
	m_relativeRotation[2] = relative.z;
	m_relativeRotation[3] = relative.w;

	// Actor 0 is the world: its frame is the hold pose, moved every frame. Actor 1's frame is the center of mass with
	// the body's own axes, so the drives pull the center of mass to the hold point and the body's rotation to the target
	PxD6Joint* joint = PxD6JointCreate(*PhysXManager::GetInstance()->GetPhysics(), nullptr, PxTransform(position + forward * m_holdDistance, heading * relative),
		body, PxTransform(body->getCMassLocalPose().p));
	if (joint == nullptr)
	{
		Logger::Warning("Grabber {}: couldn't create the joint", m_owner->GetName());
		return false;
	}
	for (PxD6Axis::Enum axis : { PxD6Axis::eX, PxD6Axis::eY, PxD6Axis::eZ, PxD6Axis::eTWIST, PxD6Axis::eSWING1, PxD6Axis::eSWING2 })
	{
		joint->setMotion(axis, PxD6Motion::eFREE);
	}
	joint->setAngularDriveConfig(PxD6AngularDriveConfig::eSLERP);
	joint->setDrivePosition(PxTransform(PxIdentity));
	joint->setDriveVelocity(PxVec3(0.0f), PxVec3(0.0f));

	m_joint = joint;
	m_body = body;
	m_held = grabbable;
	grabbable->m_holder = this;
	m_farTime = 0.0f;
	m_hasLastHoldPoint = false;
	m_holdSpeed = 0.0f;
	m_rotating = false;
	ApplyDrives();
	body->wakeUp();
	return true;
}

void GrabberComponent::ApplyDrives()
{
	if (m_joint == nullptr || m_body == nullptr)
	{
		return;
	}
	// Springs k = m w^2, c = 2 zeta m w (angular with the body's average inertia). The mass decides how snappy it is:
	// w is lowered until the pull 10 cm off the hold point (and the turn 0.5 rad off) needs no more than what Max
	// Force has left after holding the weight up (Max Torque): light things follow at Frequency, heavy ones lag, sag
	// and turn slowly. The drive's own force limit can't do this: PhysX clamps it per solver iteration, which let a
	// 40 kg box follow nearly as fast as a 10 kg one
	const float Gravity = 9.81f;
	const float mass = m_body->getMass();
	// The angular springs are made for the largest principal inertia: one drive acts on all three axes, so an axis
	// with more inertia than the spring was made for is underdamped and swings past the target. Axes with less are
	// overdamped, which only slows them a little
	const PxVec3 inertia = m_body->getMassSpaceInertiaTensor();
	const float angularInertia = std::max(std::max(inertia.x, inertia.y), std::max(inertia.z, 1.0e-4f));
	const float w = 2.0f * 3.14159265f * std::max(m_settings.Frequency, 0.1f);
	const float spareAcceleration = std::max(m_settings.MaxForce - mass * Gravity, 0.05f * m_settings.MaxForce) / std::max(mass, 0.01f);
	const float linearW = std::min(w, std::sqrt(std::max(spareAcceleration / 0.1f, 0.0f)));
	const float angularW = std::min(w, std::sqrt(std::max(m_settings.MaxTorque / angularInertia / 0.5f, 0.0f)));
	const float zeta = std::max(m_settings.Damping, 0.0f);
	const PxD6JointDrive linear(mass * linearW * linearW, 2.0f * zeta * mass * linearW, std::max(m_settings.MaxForce, 0.0f));
	m_joint->setDrive(PxD6Drive::eX, linear);
	m_joint->setDrive(PxD6Drive::eY, linear);
	m_joint->setDrive(PxD6Drive::eZ, linear);
	m_joint->setDrive(PxD6Drive::eSLERP, PxD6JointDrive(angularInertia * angularW * angularW, 2.0f * zeta * angularInertia * angularW, std::max(m_settings.MaxTorque, 0.0f)));
	// How much of the hold point's velocity the drive gets. A body following a point moving at v with a share s trails
	// by e = 2 zeta (1 - s) v / w; when the point stops the body still moves at v. It comes to rest without passing the
	// point only while the trail is at least v / (the slowest pole, w (zeta - sqrt(zeta^2 - 1))): s = 1/2 when
	// critically damped, less when overdamped. Underdamped drives overshoot anyway, they get the critical share.
	// With all of it (s = 1) an 80 kg body (w ~ 3.8) swung ~0.4 m past where the view stopped turning
	const float poleZeta = std::max(zeta, 1.0f);
	const float slowPole = poleZeta - std::sqrt(poleZeta * poleZeta - 1.0f);
	m_velocityShare = std::clamp(1.0f - 1.0f / (2.0f * poleZeta * slowPole), 0.0f, 1.0f);
	m_linearW = linearW;
}

void GrabberComponent::Release()
{
	m_rotating = false;
	if (m_held)
	{
		m_held->m_holder = nullptr;
		m_held = nullptr;
	}
	if (m_joint == nullptr)
	{
		return;
	}
	if (!PhysXManager::IsShutDown())
	{
		m_joint->release();
		// The body may already be gone (its mesh component reset first); only wake it while it's in a scene
		if (m_body && m_body->getScene())
		{
			m_body->wakeUp();
		}
	}
	m_joint = nullptr;
	m_body = nullptr;
	m_dragging = false;
	m_strain = 0.0f;
}

void GrabberComponent::Throw()
{
	PxRigidDynamic* body = m_held && m_body == m_held->GetBody() ? m_body : nullptr;
	Release();
	if (body == nullptr)
	{
		return;
	}
	PxVec3 position, forward;
	PxQuat heading;
	GetView(m_owner, position, forward, heading);
	const float speed = std::min(m_settings.ThrowImpulse / std::max(body->getMass(), 0.01f), m_settings.MaxThrowSpeed);
	body->addForce(forward * speed, PxForceMode::eVELOCITY_CHANGE);
}

void GrabberComponent::Rotate(float yawDegrees, float pitchDegrees)
{
	PxQuat relative(m_relativeRotation[0], m_relativeRotation[1], m_relativeRotation[2], m_relativeRotation[3]);
	// In the heading frame: yaw about its up, pitch about its right axis (positive pitch tips the top away)
	relative = PxQuat(yawDegrees * DegToRad, PxVec3(0.0f, 1.0f, 0.0f)) * PxQuat(pitchDegrees * DegToRad, PxVec3(1.0f, 0.0f, 0.0f)) * relative;
	relative.normalize();
	m_relativeRotation[0] = relative.x;
	m_relativeRotation[1] = relative.y;
	m_relativeRotation[2] = relative.z;
	m_relativeRotation[3] = relative.w;
	UpdateJointTarget();
}

GameObject* GrabberComponent::GetHeldObject() const
{
	return m_held && m_joint ? m_held->GetOwner() : nullptr;
}

void GrabberComponent::SetHoldDistance(float distance)
{
	m_holdDistance = ClampHoldDistance(distance);
	UpdateJointTarget();
}

Math::Vector3 GrabberComponent::GetHoldPoint() const
{
	PxVec3 position, forward;
	PxQuat heading;
	GetView(m_owner, position, forward, heading);
	const PxVec3 point = position + forward * m_holdDistance;
	return Math::Vector3(point.x, point.y, point.z);
}

void GrabberComponent::UpdateJointTarget(float deltaTime)
{
	if (m_joint == nullptr)
	{
		return;
	}
	PxVec3 position, forward;
	PxQuat heading;
	GetView(m_owner, position, forward, heading);
	const PxQuat relative(m_relativeRotation[0], m_relativeRotation[1], m_relativeRotation[2], m_relativeRotation[3]);
	// Dragging: only the point matters (no angular drive), the frame stays unturned
	const PxTransform target(position + forward * m_holdDistance, m_dragging ? PxQuat(PxIdentity) : (heading * relative).getNormalized());
	m_joint->setLocalPose(PxJointActorIndex::eACTOR0, target);
	// Part of the hold point's velocity as the drive's target velocity (in actor 0's frame, share in ApplyDrives): the
	// damping then pulls the body along instead of only holding it back. A spring alone trails a moving point by
	// speed * 2 zeta / w, which for heavy bodies (low w) reached Break Distance when walking with them
	if (deltaTime > 0.0f)
	{
		PxVec3 velocity(0.0f);
		if (m_hasLastHoldPoint)
		{
			velocity = (target.p - PxVec3(m_lastHoldPoint[0], m_lastHoldPoint[1], m_lastHoldPoint[2])) / deltaTime;
			const float speed = velocity.magnitude();
			if (speed > 20.0f)
			{
				velocity *= 20.0f / speed;
			}
		}
		m_holdSpeed = velocity.magnitude();
		velocity *= m_velocityShare;
		m_lastHoldPoint[0] = target.p.x;
		m_lastHoldPoint[1] = target.p.y;
		m_lastHoldPoint[2] = target.p.z;
		m_hasLastHoldPoint = true;
		m_joint->setDriveVelocity(target.q.rotateInv(velocity) * DriveVelocitySign, PxVec3(0.0f));
	}
	if (m_body)
	{
		m_body->wakeUp();
	}
}

void GrabberComponent::Update(float deltaTime)
{
	m_timeSinceDragBreak = std::min(m_timeSinceDragBreak + deltaTime, 1.0e6f);
	// Dropped when the body went away (reset, destroyed, made kinematic by a script)
	if (m_joint && (m_held == nullptr || m_body != m_held->GetBody() || !m_held->GetOwner()->IsActive()))
	{
		Release();
	}

	InputManager* input = InputManager::GetInstance();
	if (m_settings.BuiltInControls)
	{
		const bool grabPressed = !m_settings.GrabKey.empty() && input->GetKeyPressed(m_settings.GrabKey);
		if (m_joint)
		{
			const bool letGo = m_settings.HoldToCarry ? (m_settings.GrabKey.empty() || !input->GetKeyHeld(m_settings.GrabKey)) : grabPressed;
			if (letGo)
			{
				Release();
			}
			else if (!m_settings.ThrowKey.empty() && input->GetKeyPressed(m_settings.ThrowKey))
			{
				Throw();
			}
		}
		else if (grabPressed)
		{
			Grab();
		}
	}

	if (m_joint == nullptr)
	{
		return;
	}
	if (m_settings.BuiltInControls)
	{
		m_rotating = !m_settings.RotateKey.empty() && input->GetKeyHeld(m_settings.RotateKey);
		if (m_rotating && !m_dragging)
		{
			const Math::Vector2 mouse = input->GetMouseMovement();
			Rotate(mouse.x * m_settings.RotateSpeed, -mouse.y * m_settings.RotateSpeed);
		}
		const float wheel = input->GetMouseWheel();
		if (wheel != 0.0f)
		{
			m_holdDistance = ClampHoldDistance(m_holdDistance + wheel * m_settings.ScrollStep);
		}
	}
	UpdateJointTarget(deltaTime);

	const PxVec3 target = m_joint->getLocalPose(PxJointActorIndex::eACTOR0).p;
	if (m_dragging)
	{
		// The spring's pull (stiffness * stretch) over Drag Break Force for a moment: too heavy, let go. Measured here,
		// PhysX's joint break force doesn't count drive forces
		const PxVec3 attach = m_body->getGlobalPose().transform(m_joint->getLocalPose(PxJointActorIndex::eACTOR1).p);
		const float pull = std::max(m_settings.DragStiffness, 1.0f) * (attach - target).magnitude();
		m_strain = pull / std::max(m_settings.DragBreakForce, 1.0f);
		m_strainTime = m_strain > 1.0f ? m_strainTime + deltaTime : 0.0f;
		if (m_strainTime > 0.25f)
		{
			m_timeSinceDragBreak = 0.0f;
			Release();
		}
		return;
	}
	// Stuck behind something, or pulled away by something heavier: let go
	const PxVec3 center = (m_body->getGlobalPose() * m_body->getCMassLocalPose()).p;
	// The trail of a body following a moving hold point (see ApplyDrives) doesn't count: only being held back does
	const float zeta = std::max(m_settings.Damping, 0.0f);
	const float trail = m_holdSpeed * 2.0f * zeta * (1.0f - m_velocityShare) / std::max(m_linearW, 0.1f);
	m_farTime = (center - target).magnitude() > m_settings.BreakDistance + trail ? m_farTime + deltaTime : 0.0f;
	if (m_farTime > 0.3f)
	{
		Release();
	}
}

void GrabberComponent::Reset()
{
	Release();
	m_holdDistance = 1.5f;
}

void GrabberComponent::OnActiveChanged(bool active)
{
	if (!active)
	{
		Release();
	}
}

Json::Object GrabberComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Reach", m_settings.Reach);
	object.emplace("MinHoldDistance", m_settings.MinHoldDistance);
	object.emplace("MaxHoldDistance", m_settings.MaxHoldDistance);
	object.emplace("ScrollStep", m_settings.ScrollStep);
	object.emplace("MaxMass", m_settings.MaxMass);
	object.emplace("MaxForce", m_settings.MaxForce);
	object.emplace("MaxTorque", m_settings.MaxTorque);
	object.emplace("Frequency", m_settings.Frequency);
	object.emplace("Damping", m_settings.Damping);
	object.emplace("BreakDistance", m_settings.BreakDistance);
	object.emplace("RotateSpeed", m_settings.RotateSpeed);
	object.emplace("ThrowImpulse", m_settings.ThrowImpulse);
	object.emplace("MaxThrowSpeed", m_settings.MaxThrowSpeed);
	object.emplace("AllowDrag", m_settings.AllowDrag);
	object.emplace("DragStiffness", m_settings.DragStiffness);
	object.emplace("DragDamping", m_settings.DragDamping);
	object.emplace("DragBreakForce", m_settings.DragBreakForce);
	object.emplace("LiftSpeed", m_settings.LiftSpeed);
	object.emplace("DragSpeed", m_settings.DragSpeed);
	object.emplace("BuiltInControls", m_settings.BuiltInControls);
	object.emplace("HoldToCarry", m_settings.HoldToCarry);
	object.emplace("GrabKey", m_settings.GrabKey);
	object.emplace("RotateKey", m_settings.RotateKey);
	object.emplace("ThrowKey", m_settings.ThrowKey);
	return object;
}

void GrabberComponent::LoadComponent(const rapidjson::Value& object)
{
	auto number = [&](const char* name, float& value)
	{
		if (object.HasMember(name) && object[name].IsNumber()) value = object[name].GetFloat();
	};
	auto flag = [&](const char* name, bool& value)
	{
		if (object.HasMember(name) && object[name].IsBool()) value = object[name].GetBool();
	};
	auto text = [&](const char* name, std::string& value)
	{
		if (object.HasMember(name) && object[name].IsString()) value = object[name].GetString();
	};
	number("Reach", m_settings.Reach);
	number("MinHoldDistance", m_settings.MinHoldDistance);
	number("MaxHoldDistance", m_settings.MaxHoldDistance);
	number("ScrollStep", m_settings.ScrollStep);
	number("MaxMass", m_settings.MaxMass);
	number("MaxForce", m_settings.MaxForce);
	number("MaxTorque", m_settings.MaxTorque);
	number("Frequency", m_settings.Frequency);
	number("Damping", m_settings.Damping);
	number("BreakDistance", m_settings.BreakDistance);
	number("RotateSpeed", m_settings.RotateSpeed);
	number("ThrowImpulse", m_settings.ThrowImpulse);
	number("MaxThrowSpeed", m_settings.MaxThrowSpeed);
	flag("AllowDrag", m_settings.AllowDrag);
	number("DragStiffness", m_settings.DragStiffness);
	number("DragDamping", m_settings.DragDamping);
	number("DragBreakForce", m_settings.DragBreakForce);
	number("LiftSpeed", m_settings.LiftSpeed);
	number("DragSpeed", m_settings.DragSpeed);
	flag("BuiltInControls", m_settings.BuiltInControls);
	flag("HoldToCarry", m_settings.HoldToCarry);
	text("GrabKey", m_settings.GrabKey);
	text("RotateKey", m_settings.RotateKey);
	text("ThrowKey", m_settings.ThrowKey);
}

#ifdef EDITOR
void GrabberComponent::ComponentEditor()
{
	auto keyField = [](const char* label, std::string& key, const char* tooltip)
	{
		char buffer[32] = {};
		key.copy(buffer, sizeof(buffer) - 1);
		if (ImGui::InputText(label, buffer, sizeof(buffer)))
		{
			key = buffer;
		}
		ImGui::SetItemTooltip("%s", tooltip);
	};
	ImGui::TextWrapped("Put it on the object you look through (the camera). Picks up objects with a Grabbable Component.");
	ImGui::DragFloat("Reach", &m_settings.Reach, 0.05f, 0.1f, 100.0f, "%.2f m");
	ImGui::SetItemTooltip("How far from this object's position, along its front, things can be picked up");
	ImGui::DragFloatRange2("Hold Distance", &m_settings.MinHoldDistance, &m_settings.MaxHoldDistance, 0.05f, 0.1f, 100.0f, "%.2f m", "%.2f m");
	ImGui::SetItemTooltip("From here to the held object's center of mass, the scroll wheel moves it between these");
	ImGui::DragFloat("Scroll Step", &m_settings.ScrollStep, 0.01f, 0.0f, 5.0f, "%.2f m");
	ImGui::DragFloat("Max Mass", &m_settings.MaxMass, 1.0f, 0.0f, 100000.0f, "%.0f kg");
	ImGui::SetItemTooltip("Heavier bodies can't be picked up");
	ImGui::DragFloat("Max Force", &m_settings.MaxForce, 5.0f, 0.0f, 1.0e6f, "%.0f N");
	ImGui::SetItemTooltip("How hard it can pull. Holding a body up takes mass x 9.81 N of it, the rest moves it: "
		"light things follow quickly, heavy ones lag and sag. Above Max Force / 9.81 kg a body can't be lifted");
	ImGui::DragFloat("Max Torque", &m_settings.MaxTorque, 1.0f, 0.0f, 1.0e6f, "%.0f Nm");
	ImGui::SetItemTooltip("How hard it can turn the held object: big heavy things turn slower");
	ImGui::DragFloat("Frequency", &m_settings.Frequency, 0.1f, 0.1f, 30.0f, "%.1f Hz");
	ImGui::SetItemTooltip("How stiffly bodies follow the hold point while under the force limit: higher is snappier");
	ImGui::DragFloat("Damping", &m_settings.Damping, 0.01f, 0.0f, 3.0f, "%.2f");
	ImGui::SetItemTooltip("1 = settles without overshooting, lower swings");
	ImGui::DragFloat("Break Distance", &m_settings.BreakDistance, 0.05f, 0.05f, 50.0f, "%.2f m");
	ImGui::SetItemTooltip("Dropped when it stays this far from the hold point, e.g. stuck behind a wall");
	ImGui::DragFloat("Rotate Speed", &m_settings.RotateSpeed, 0.01f, 0.0f, 10.0f, "%.2f deg/px");
	ImGui::DragFloat("Throw Impulse", &m_settings.ThrowImpulse, 1.0f, 0.0f, 10000.0f, "%.0f N s");
	ImGui::SetItemTooltip("Throw speed = impulse / mass: 120 N s throws 10 kg at 12 m/s, 40 kg at 3 m/s");
	ImGui::DragFloat("Max Throw Speed", &m_settings.MaxThrowSpeed, 0.1f, 0.0f, 100.0f, "%.1f m/s");
	ImGui::Checkbox("Allow Drag", &m_settings.AllowDrag);
	ImGui::SetItemTooltip("Bodies heavier than Max Mass are dragged by the grabbed point (a spring) instead of not at all");
	if (m_settings.AllowDrag)
	{
		ImGui::DragFloat("Drag Stiffness", &m_settings.DragStiffness, 10.0f, 1.0f, 1.0e6f, "%.0f N/m");
		ImGui::SetItemTooltip("How hard the drag spring pulls per meter it is stretched");
		ImGui::DragFloat("Drag Damping", &m_settings.DragDamping, 0.01f, 0.0f, 3.0f, "%.2f");
		ImGui::DragFloat("Drag Break Force", &m_settings.DragBreakForce, 10.0f, 0.0f, 1.0e6f, "%.0f N");
		ImGui::SetItemTooltip("When moving it takes more than this (for a quarter second) it lets go: too heavy to drag. "
			"Sliding takes about friction x mass x 9.81 N (0.5 x 300 kg x 9.81 = 1470 N)");
		ImGui::DragFloat("Drag Speed", &m_settings.DragSpeed, 0.01f, 0.0f, 1.0f, "%.2f");
		ImGui::SetItemTooltip("Walking speed multiplier while dragging (GetMoveSpeedFactor), lower still as the spring strains");
	}
	ImGui::DragFloat("Lift Speed", &m_settings.LiftSpeed, 0.01f, 0.0f, 1.0f, "%.2f");
	ImGui::SetItemTooltip("Walking speed multiplier carrying something of Max Mass, lighter things slow down less (GetMoveSpeedFactor)");
	ImGui::Checkbox("Built-In Controls", &m_settings.BuiltInControls);
	ImGui::SetItemTooltip("The component reads the keys itself. Off: a script calls Grab / Release / Throw / Rotate / SetHoldDistance");
	if (m_settings.BuiltInControls)
	{
		ImGui::Checkbox("Hold To Carry", &m_settings.HoldToCarry);
		ImGui::SetItemTooltip("Off: the grab key picks up and drops. On: carried while the key is held");
		keyField("Grab Key", m_settings.GrabKey, "Key name as in Input:GetKeyPressed (e, f, mouse1, mouse2...)");
		keyField("Rotate Key", m_settings.RotateKey, "Held: the mouse turns the object (scripts can ask IsRotatingHeldObject() to stop mouse look)");
		keyField("Throw Key", m_settings.ThrowKey, "Empty = no throwing");
	}
	if (GameObject* held = GetHeldObject())
	{
		ImGui::Text("%s %s, %.2f m away", m_dragging ? "Dragging" : "Holding", held->GetName().c_str(), m_holdDistance);
		if (m_dragging)
		{
			ImGui::Text("Strain %.0f%%", m_strain * 100.0f);
		}
	}
}

void GrabberComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}
	// The reach along the view, and the hold distance range
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	Math::Vector3 front = world.GetFront();
	front.Normalize();
	const Math::Vector3 position = world.GetPosition();
	Render::DrawLine(position, position + front * m_settings.Reach, Math::Vector4(1.0f, 0.75f, 0.4f, 1.0f));
	Render::DrawWireSphere(position + front * m_settings.MinHoldDistance, 0.05f, Math::Vector4(0.4f, 1.0f, 0.5f, 1.0f));
	Render::DrawWireSphere(position + front * m_settings.MaxHoldDistance, 0.05f, Math::Vector4(0.4f, 1.0f, 0.5f, 1.0f));
}
#endif
