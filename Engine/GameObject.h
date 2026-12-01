#pragma once
#include "pch.h"
#include "Matrix.h"
#include "Vector3.h"

class Component;
class Mesh;
class Triangle;
class CharacterControllerComponent;
class AudioSourceComponent;
class NavmeshActorComponent;
class RagdollComponent;
class ArmIKComponent;
class VehicleComponent;
class GrabbableComponent;
class GrabberComponent;
class ObjectManager;
class Prefab;
class RigidbodyComponent;
class MeshComponent;
class LightComponent;
class AnimatorComponent;

class GameObject
{
public:
	GameObject();
	GameObject(size_t id);
	~GameObject();
	const Math::Matrix& GetWorldMatrix() { return m_worldMatrix; }
	const Math::Matrix& GetLocalMatrix() { return m_localMatrix; }
	void SetWorldMatrix(const Math::Matrix& worldMatrix);
	void SetLocalMatrix(const Math::Matrix& localMatrix);
	void SetPosition(const Math::Vector3& position);
	const Math::Vector3& GetPosition();

	void SetLocalPosition(const Math::Vector3& position);
	const Math::Vector3& GetLocalPosition();

	// Rotations are in radians
	void SetRotation(const Math::Vector3& rotationInRadians);
	void SetLocalRotation(const Math::Vector3& rotationInRadians);
	void Rotate(const Math::Vector3& rotationInRadians);
	void SetScale(const Math::Vector3& scale);
	Math::Vector3 GetScale() const;
	Math::Vector3 GetFront() const;
	Math::Vector3 GetLeft() const;
	Math::Vector3 GetUp() const;
	Math::Vector3 GetRotation();
	Math::Vector3 GetLocalRotation();

	// Pushes the current world matrix to any physics actors owned by this object
	void SyncPhysicsActors();

	void SetWorldMatrixNoUpdate(const Math::Matrix& worldMatrix);
	void SetLocalMatrixNoUpdate(const Math::Matrix& localMatrix);

	bool HasGameObjectInParentHierarchy(GameObject* gameObject);

	// Changing the parent detaches the object from the bone it was attached to
	void SetParent(GameObject* newParent);
	GameObject* GetParent() { return m_parent; }

	// Attaches the object to a bone of the parent's skeletal mesh, the local matrix is then relative to the bone.
	// Empty attaches it to the parent itself. keepWorld leaves the object where it is, otherwise the local matrix is kept
	void SetParentBone(const std::string& bone, bool keepWorld = true);
	const std::string& GetParentBone() const { return m_parentBone; }
	// Transform the local matrix is relative to, the parent's world matrix or the bone's
	Math::Matrix GetParentMatrix();
	// Recomputes the world matrix of this object and its children from their local matrices
	void FollowParent();
	const std::vector<GameObject*> GetChildren() { return m_children; }

	void DestroyOnReset();
	bool ShouldDestroyOnReset() const;

	// Inactive objects are not updated or rendered and have no physics. Scene objects that scripts destroy
	// during play are deactivated instead (SetActive(false), "removed"), so the scene is intact again when the
	// simulation resets. An object is also inactive while it or a parent is disabled (SetEnabled)
	void SetActive(bool active);
	bool IsActive() const { return m_active && m_enabledInHierarchy; }
	// Destroyed by a script during play and waiting for the reset: hidden from the editor, not found by name
	bool IsRemoved() const { return !m_active; }

	// The object's own on / off switch, saved with the scene (the eye in the hierarchy, Lua SetEnabled). Turning an
	// object off turns off everything below it, which is how a group switches a whole area of a level
	void SetEnabled(bool enabled);
	bool IsEnabled() const { return m_enabled; }
	// Enabled, and so is every parent
	bool IsEnabledInHierarchy() const { return m_enabledInHierarchy; }

	// A group is a folder of the hierarchy: an object without components that other objects are put under, to sort
	// them and to switch them on and off together. Saved as "Group"
	bool IsGroup() const { return m_isGroup; }
	void SetGroup(bool group) { m_isGroup = group; }

	void RemoveComponent(std::shared_ptr<Component> component);
	void AddComponent(std::shared_ptr<Component> component);
	std::vector<std::shared_ptr<Component>>& GetComponents() { return m_components; };
	template<typename T>
	inline std::shared_ptr<T> GetComponentOfType() const
	{
		for (const auto& component : m_components)
		{
			auto castedComponent = std::dynamic_pointer_cast<T>(component);
			if (castedComponent) {
				return castedComponent;
			}
		}
		return nullptr;
	}


	// hax for lua script getter
	CharacterControllerComponent*	GetCharacterControllerComponent() const;
	AudioSourceComponent*			GetAudioSourceComponent() const;
	NavmeshActorComponent*			GetNavmeshActorComponent() const;
	RigidbodyComponent*				GetRigidbodyComponent() const;
	MeshComponent*					GetMeshComponent() const;
	AnimatorComponent*				GetAnimatorComponent() const;
	RagdollComponent*				GetRagdollComponent() const;
	ArmIKComponent*					GetArmIKComponent() const;
	VehicleComponent*				GetVehicleComponent() const;
	GrabbableComponent*				GetGrabbableComponent() const;
	GrabberComponent*				GetGrabberComponent() const;
	LightComponent*					GetLightComponent() const;

	void SetName(const std::string& name);
	const std::string& GetName() { return m_name; }

	GameObject* GetRootGameObject();

	unsigned long long GetId() const;
	// Order the objects were created in, scenes load in file order, so it is the order of the hierarchy and of saved scenes
	unsigned long long GetCreationIndex() const { return m_creationIndex; }
	void SetCreationIndex(unsigned long long index) { m_creationIndex = index; }

	bool IsPrefab() const;
	void SetPrefab(std::shared_ptr<Prefab> prefab) { m_prefab = prefab; }
	std::shared_ptr<Prefab> GetPrefab() { return m_prefab; }

	bool IsPartOfPrefabHierarchy();
	// The prefab instance this object is part of (itself or an ancestor), null when it is not part of one
	GameObject* GetPrefabInstanceRoot();

	void UpdateTransform();
private:
	friend class ObjectManager;
	void UpdateLocalMatrix();


	void Start();
	void Reset();

	void AddChild(GameObject* gameObject);
	void RemoveChild(GameObject* gameObject);

	void UpdateChildrenGlobalMatrix();
	// Recomputes m_enabledInHierarchy here and below, telling the components of objects that turned on or off
	void RefreshEnabledInHierarchy();
	void NotifyActiveChanged(bool wasActive);




	std::vector<GameObject*> m_children;
	GameObject* m_parent = nullptr;
	std::string m_parentBone;
	std::vector<std::shared_ptr<Component>> m_components;
	std::string m_name;

	Math::Matrix m_worldMatrix;
	Math::Matrix m_localMatrix;
#ifdef EDITOR
	Math::Matrix m_initialWorldMatrix;
	Math::Matrix m_initialLocalMatrix;
	// Scripts can reparent objects while playing, the hierarchy is put back on reset
	bool m_hasInitialParent = false;
	GameObject* m_initialParent = nullptr;
	std::string m_initialParentBone;
	size_t m_initialChildIndex = 0;
	bool m_initialEnabled = true;
#endif // EDITOR

	bool m_shouldDestroyOnReset;
	bool m_active = true;
	bool m_enabled = true;
	bool m_enabledInHierarchy = true;
	bool m_isGroup = false;

	std::shared_ptr<Prefab> m_prefab;

	unsigned long long m_id;
	unsigned long long m_creationIndex = 0;
	
};


