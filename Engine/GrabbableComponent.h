#pragma once
#include "Component.h"

namespace physx { class PxRigidDynamic; }
class GrabberComponent;

// Marks a simulated body (mesh physics type Dynamic, a Rigidbody, a Compound Body, a vehicle or a felled tree's log, not kinematic) as something a Grabber Component can
// pick up and carry. It has no settings: how it handles comes from its mass (heavier = slower to follow, turn and
// throw, more sag under the grabber's Max Force) and the grabber's settings
class GrabbableComponent : public Component
{
public:
	GrabbableComponent(GameObject* owner);
	GrabbableComponent(GameObject* owner, GrabbableComponent* other);
	~GrabbableComponent();
	Component::Type GetComponentType() override { return Component::Type::Grabbable; }

	void Reset() override;
	void OnActiveChanged(bool active) override;
#ifdef EDITOR
	void ComponentEditor() override;
#endif

	// The body a grabber holds: the owner's simulated mesh or rigidbody actor while playing, else null
	physx::PxRigidDynamic* GetBody() const;
	float GetMass() const;
	bool IsHeld() const { return m_holder != nullptr; }
	GrabberComponent* GetHolder() const { return m_holder; }
	// Makes the grabber let go (the body is about to go away, e.g. a log being cut)
	void ReleaseFromHolder();

private:
	friend class GrabberComponent;
	GrabberComponent* m_holder = nullptr; // set by the grabber holding it
};
