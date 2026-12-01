#pragma once
#include "Component.h"
#include "iPhysics.h"
#include "Matrix.h"
#include "Vector3.h"

namespace physx { class PxRigidDynamic; }

// One simulated body made of the object's own mesh and every mesh below it (a basket of cubes, a crate of planks):
// while playing, each of those meshes whose physics type collides (Static or Dynamic, not No Collision, Trigger or
// Vehicle) becomes a convex hull shape of this object's body instead of an actor of its own. The object moves with the
// body and its children with it. Each part weighs its mesh component's Mass, Mass here overrides the total. A Grabbable
// Component on the same object picks the whole thing up
class CompoundBodyComponent : public Component, public Physics::InterpolatedBody
{
public:
	struct Settings
	{
		float Mass = 0.0f;			// kg, 0 = the parts' masses added up
		float LinearDamping = 0.05f;
		float AngularDamping = 0.1f;
		bool Kinematic = false;		// moved by scripts (SetPosition / SetTransform), pushes others, nothing pushes it
	};

	CompoundBodyComponent(GameObject* owner);
	CompoundBodyComponent(GameObject* owner, CompoundBodyComponent* other);
	~CompoundBodyComponent() override;
	Component::Type GetComponentType() override { return Component::Type::CompoundBody; }

	void Start() override;
	void Reset() override;
	void OnActiveChanged(bool active) override;
	void CapturePreviousPose() override;
	void WriteInterpolatedPose(float alpha) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
	void ComponentEditor() override;
#endif

	Settings& GetSettings() { return m_settings; }
	// The body while playing, null in edit mode or when no part collides
	physx::PxRigidDynamic* GetActor() const { return m_actor; }
	int GetPartCount() const { return m_partCount; }
	float GetMass() const;
	Math::Vector3 GetLinearVelocity() const;
	void SetLinearVelocity(const Math::Vector3& velocity);
	Math::Vector3 GetAngularVelocity() const;
	void AddImpulse(const Math::Vector3& impulse);
	void AddImpulseAtPosition(const Math::Vector3& impulse, const Math::Vector3& position);
	// A script moved the object (Lua SetPosition / SetTransform): the body goes there (kinematic: is moved there)
	void SyncActorToOwner();

	// The compound body a mesh on this object belongs to (on it or above it), null when none: its mesh component then
	// makes no actor of its own
	static CompoundBodyComponent* FindFor(GameObject* object);

private:
	void ReleaseActor();

	Settings m_settings;
	physx::PxRigidDynamic* m_actor = nullptr;
	int m_partCount = 0;
	Math::Matrix m_initialWorld;
	bool m_started = false;
	float m_previousPose[7] = {};
	bool m_hasPreviousPose = false;
	bool m_wasAwake = true;
};
