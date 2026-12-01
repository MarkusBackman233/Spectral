#pragma once
#include <memory>
#include "Component.h"
#include "Matrix.h"
#include "AnimatorComponent.h"
#include "GpuSkinning.h"
#include "Model.h"
#include <map>
class Mesh;
class DefaultMaterial;
class Model;
struct SubMesh;

namespace physx
{
	class PxRigidActor;
	class PxRigidDynamic;
}
class MeshComponent : public Component, public std::enable_shared_from_this<MeshComponent>
{
public:
	MeshComponent(GameObject* owner);
	MeshComponent(GameObject* owner, MeshComponent* meshComponent);
	MeshComponent(GameObject* owner, std::shared_ptr<Model> mesh);

	~MeshComponent();

	Component::Type GetComponentType() override { return Component::Type::Mesh; };

	void Start() override;
	void Reset() override;
	void OnActiveChanged(bool active) override;
	void Render() override;
	void Update(float deltaTime) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
#endif // EDITOR

	std::shared_ptr<Model> GetMesh() { return m_mesh; }
	void SetMesh(std::shared_ptr<Model> mesh);

	// Physics type uses PhysXManager::PhysicsType values, PhysXManager::NoCollision disables the actor
	void SetPhysicsType(int physicsType);
	int GetPhysicsType() const { return m_physicsType; }
	// A trigger volume: a kinematic actor with the model's convex hull as a trigger shape that follows the object,
	// scripts get OnTriggerEnter / Stay / Leave. Raycasts and character controllers pass through it
	bool IsTrigger() const;

	// Auto: the model's triangles for static (and kinematic) actors, so tunnels, stairs and doorways are walkable,
	// a convex hull for dynamic ones. Convex: always the hull (cheap, solid). Triangle Mesh: also for kinematic actors
	enum class CollisionShape { Auto, ConvexHull, TriangleMesh };
	void SetCollisionShape(CollisionShape shape) { m_collisionShape = shape; }
	CollisionShape GetCollisionShape() const { return m_collisionShape; }
	physx::PxRigidActor* GetActor() { return m_actor; }

	// Pushes the owners transform to the actor (kinematic target for kinematic actors)
	void SyncActorToOwner();
	// Simulated (dynamic, not kinematic) bodies are drawn between their last two physics steps like vehicles, so a
	// body riding on a vehicle stays where it is drawn (PhysXManager::TickSimulation calls these)
	void CapturePreviousPose();
	void WriteInterpolatedPose(float alpha);

	// Runtime physics helpers, mostly used by scripts
	bool IsDynamic() const;
	bool IsKinematic() const;
	void SetKinematic(bool kinematic);
	void AddForce(const Math::Vector3& force);
	void AddImpulse(const Math::Vector3& impulse);
	void AddImpulseAtPosition(const Math::Vector3& impulse, const Math::Vector3& position);
	void AddTorqueImpulse(const Math::Vector3& torque);
	void SetLinearVelocity(const Math::Vector3& velocity);
	// The body's velocity when physics moves it, otherwise how fast the object moved during the last update
	// (static, kinematic, trigger and No Collision meshes moved by scripts, animation or navigation)
	Math::Vector3 GetLinearVelocity() const;
	void SetAngularVelocity(const Math::Vector3& velocity);
	Math::Vector3 GetAngularVelocity() const;
	float GetMass() const;
	void SetMass(float mass);
	void SetGravityEnabled(bool enabled);
	void SetLinearDamping(float damping);
	void SetAngularDamping(float damping);
	void WakeUp();

	bool IsVisible() const { return m_visible; }
	void SetVisible(bool visible) { m_visible = visible; }

	// Overrides every material of the model for this component only
	void SetMaterialOverride(const std::string& materialName);
	std::shared_ptr<DefaultMaterial> GetMaterialOverride() { return m_materialOverride; }

	// Material slots of this object, they replace the model's material with the same index.
	// Null uses the model's material again
	void SetMaterial(size_t slot, std::shared_ptr<DefaultMaterial> material);
	bool HasMaterial(size_t slot) const { return slot < m_materials.size() && m_materials[slot]; }
	// The material a slot is drawn with
	std::shared_ptr<DefaultMaterial> GetMaterial(size_t slot);
	// Lua per object shader values: from the first call the object draws with its own copies of its materials (every
	// slot, or the override), other objects using them aren't changed. Reset puts the shared ones back
	void MakeMaterialsUnique();
	// What the object draws with: the override, or one material per slot
	std::vector<std::shared_ptr<DefaultMaterial>> GetDrawnMaterials();

	// Evaluates the skeleton (animation and bone offsets) and moves the objects attached to bones.
	// Called for every mesh before anything renders, so attached objects are drawn where their bone is this frame
	void UpdatePose();
	// Model space transform of a skeleton node in the current pose, false when the model has no such node
	bool GetBoneModelMatrix(int32_t node, Math::Matrix& matrix);
	bool GetBoneModelMatrix(const std::string& bone, Math::Matrix& matrix);
	// Moves a node to a model space transform by changing its offset
	void SetBoneModelMatrix(int32_t node, const Math::Matrix& matrix);

	// Offsets pose bones on top of the animation (or the bind pose), they are applied in the bone's local space
	void SetBoneOffset(const std::string& bone, const Math::Matrix& offset);
	void ResetBoneOffset(const std::string& bone);
	void ResetBoneOffsets();
	bool HasBoneOffset(const std::string& bone) const { return m_boneOffsets.find(bone) != m_boneOffsets.end(); }

#ifdef EDITOR
	// Bone picked in the component editor, -1 when the object itself is edited
	int32_t GetSelectedBone() const { return m_selectedBone; }
	void SetSelectedBone(int32_t node) { m_selectedBone = node; }
#endif // EDITOR

private:
	void RenderSubMesh(const SubMesh& subMesh, const SkeletonPose* pose);
	bool IsPoseValid() const;
#ifdef EDITOR
	void EditBones();
#endif // EDITOR
	// Per component copy of a skinned mesh that holds the animated vertices
	std::shared_ptr<Mesh> GetSkinnedMesh(const std::shared_ptr<Mesh>& source);
	std::unordered_map<std::shared_ptr<Mesh>, std::shared_ptr<Mesh>> m_skinnedMeshes;
	const Model* m_skinnedModel = nullptr;
	GpuSkinning::Palette m_skinningPalette;

	std::map<std::string, Math::Matrix> m_boneOffsets;
	// Node transforms before the offsets are applied, from the animation or the bind pose
	std::vector<Math::Matrix> m_basePose;
	std::vector<Math::Matrix> m_localPose;
	SkeletonPose m_pose;
	const Model* m_poseModel = nullptr;
	// False while the model is drawn in its bind pose without skinning
	bool m_isPosed = false;
#ifdef EDITOR
	int32_t m_selectedBone = -1;
#endif // EDITOR

	std::shared_ptr<Model> m_mesh;
	std::shared_ptr<DefaultMaterial> m_materialOverride;
	bool m_uniqueMaterials = false;
	std::vector<std::shared_ptr<DefaultMaterial>> m_materials;
#ifdef EDITOR
	void EditMaterials();
#endif // EDITOR

	void ReleaseActor();
	float m_previousPose[7] = {}; // physx::PxTransform: quaternion x y z w, position x y z
	bool m_hasPreviousPose = false;
	bool m_wasAwake = false;
	bool m_interpolated = false; // registered with PhysXManager

	physx::PxRigidDynamic* GetDynamicActor() const;

	Math::Matrix m_initialMatrix;
	// Position change per second, measured in Update for meshes that physics doesn't move
	Math::Vector3 m_lastPosition;
	Math::Vector3 m_measuredVelocity;
	physx::PxRigidActor* m_actor = nullptr;
	float m_mass = 1.0f;
	int m_physicsType = 0;
	CollisionShape m_collisionShape = CollisionShape::Auto;
	// The actor's shape is a triangle mesh: it can't be simulated, and its pose handles mirrored objects
	bool m_triangleShape = false;
	bool m_kinematic = false;
	bool m_compoundPart = false; // Between Start and Reset: a Compound Body Component above holds its shape
	bool m_visible = true;

	// State scripts can change at runtime, restored on reset
	struct InitialState
	{
		bool Valid = false;
		bool Kinematic = false;
		bool Visible = true;
		float Mass = 1.0f;
		std::shared_ptr<DefaultMaterial> MaterialOverride;
		std::vector<std::shared_ptr<DefaultMaterial>> Materials;
		std::map<std::string, Math::Matrix> BoneOffsets;
	} m_initialState;
};

