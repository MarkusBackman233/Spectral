#pragma once
#include "Component.h"
#include "Matrix.h"
#include <string>
#include <vector>

class Model;
namespace physx
{
	class PxRigidDynamic;
	class PxJoint;
}

// Ragdoll for the skinned model of the owner's mesh component. Every listed bone gets a capsule fitted to the vertices
// skinned to it (and to the bones below it that aren't listed). While the game plays and the ragdoll isn't active the
// capsules are hitboxes: they follow the animation and only answer raycasts (hit.gameObject is the owner).
// Activate turns them into rigid bodies joined at the bones, which then drive the listed bones. The other bones keep
// their animated transforms relative to them
class RagdollComponent : public Component
{
public:
	struct BodySettings
	{
		std::string Bone;
		float Swing = 45.0f; // Degrees the body can bend away from the pose it had when the ragdoll started
		float Twist = 25.0f; // Degrees it can turn around its own length
		// Capsule size in model units, 0 = fitted to the skinned vertices. Length is the part along the bone,
		// a capsule shorter than its diameter is a sphere
		float Radius = 0.0f;
		float Length = 0.0f;
	};

	RagdollComponent(GameObject* owner);
	RagdollComponent(GameObject* owner, RagdollComponent* other);
	~RagdollComponent();

	Component::Type GetComponentType() override { return Component::Type::Ragdoll; }

	void Start() override;
	void Reset() override;
	void OnActiveChanged(bool active) override;
	void Update(float deltaTime) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

	// Starts the simulation. The bodies keep the velocity they had in the animation, a non zero impulse pushes the
	// body closest to position
	void Activate(const Math::Vector3& impulse, const Math::Vector3& position);
	bool IsActive() const { return m_active; }
	// Pushes the body closest to position, only while active
	void AddImpulse(const Math::Vector3& impulse, const Math::Vector3& position);
	// The listed bone whose capsule is closest to a world position (e.g. a raycast hit), empty without bodies
	std::string GetClosestBone(const Math::Vector3& position) const;

	// MeshComponent::UpdatePose calls this while active: the simulated bones get the bodies' transforms
	void ApplyPose(const Model& model, std::vector<Math::Matrix>& localPose) const;

	// Pelvis, spine, head, upper and lower arms and legs, found by their names
	static std::vector<BodySettings> AutoSetup(const Model& model);
	// Fills the Radius and Length of the bodies that have 0 with the sizes fitted to the mesh
	static void FillFittedSizes(const Model& model, std::vector<BodySettings>& bodies);

	float GetMass() const { return m_mass; }

private:
	// A capsule along the body's x axis, in model space
	struct Shape
	{
		int32_t Node = -1;
		int32_t ParentBody = -1;
		size_t Settings = 0;
		float Radius = 0.1f;
		float Length = 0.0f; // Along the bone, the capsule's straight part is max(0, Length - 2 * Radius)
		float HalfHeight = 0.0f;
		float Volume = 0.0f;
		Math::Matrix BodyBind;   // Body transform in the bind pose
		Math::Matrix BodyToBone; // Body = BodyToBone * bone, constant for every pose
		Math::Matrix BoneToBody; // Inverse
	};

	// Fits the capsules to the model, cached until the model or the bone list changes
	const std::vector<Shape>& GetShapes(const Model& model);
	static std::vector<Shape> FitShapes(const Model& model, const std::vector<BodySettings>& bodies);
	std::shared_ptr<Model> GetModel() const;
	// World transform of a body (unscaled), from the current pose of its bone
	bool GetBodyWorld(const Shape& shape, Math::Matrix& world) const;
	float GetOwnerScale() const;
	int FindClosestBody(const Math::Vector3& position) const;

	void CreateBodies();
	void ReleaseBodies();

	std::vector<BodySettings> m_bodies;
	float m_mass = 70.0f;

	std::vector<Shape> m_shapes;
	const Model* m_shapesModel = nullptr;
	std::string m_shapesKey;

	std::vector<physx::PxRigidDynamic*> m_actors;
	std::vector<physx::PxJoint*> m_joints;
	// Hitbox poses of the last two frames, the bodies start with that velocity
	std::vector<Math::Matrix> m_previousWorld;
	std::vector<Math::Matrix> m_currentWorld;
	float m_lastDeltaTime = 0.0f;
	bool m_active = false;
	// The bone list was empty and filled by AutoSetup when the game started
	bool m_autoSetupAtStart = false;
	uint32_t m_id = 0;
};
