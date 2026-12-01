
#include "GameObject.h"
#include "Component.h"
#include "CharacterControllerComponent.h"
#include "NavmeshActorComponent.h"
#include "AudioSourceComponent.h"
#include "random"
#include "RigidbodyComponent.h"
#include "MathFunctions.h"
#include "ObjectManager.h"
#include "MeshComponent.h"
#include "LightComponent.h"
#include "AnimatorComponent.h"
#include "RagdollComponent.h"
#include "ArmIKComponent.h"
#include "VehicleComponent.h"
#include "CompoundBodyComponent.h"
#include "GrabbableComponent.h"
#include "GrabberComponent.h"
#include "BrushComponent.h"


#define INVALID_PREFAB_ID std::numeric_limits<size_t>::max()

GameObject::GameObject()
	: m_components{}
	, m_shouldDestroyOnReset(false)
	, m_prefab(nullptr)
{
	std::random_device rd;
	std::mt19937_64 eng(rd());
	std::uniform_int_distribution<unsigned long long> distr;
	m_id = distr(eng);


}
GameObject::GameObject(size_t id)
	: m_components{}
	, m_shouldDestroyOnReset(false)
	, m_prefab(nullptr)
	, m_id(id)
{
}

GameObject::~GameObject()
{

}

void GameObject::SetWorldMatrix(const Math::Matrix& worldMatrix)
{
	m_worldMatrix = worldMatrix;
	UpdateTransform();
}

void GameObject::SetLocalMatrix(const Math::Matrix& localMatrix)
{
	m_localMatrix = localMatrix;
	if (GetParent())
	{
		m_worldMatrix = localMatrix * GetParentMatrix();
	}

	UpdateTransform();
}

void GameObject::SetPosition(const Math::Vector3& position)
{
	m_worldMatrix.SetPosition(position);
	UpdateTransform();
	SyncPhysicsActors();
}

void GameObject::SetLocalPosition(const Math::Vector3& position)
{
	m_localMatrix.SetPosition(position);
	if (GetParent())
	{
		m_worldMatrix = m_localMatrix * GetParentMatrix();
	}
	UpdateTransform();
	SyncPhysicsActors();
}

void GameObject::SyncPhysicsActors()
{
	if (auto rigidbody = GetComponentOfType<RigidbodyComponent>())
	{
		if (rigidbody->GetActor())
		{
			rigidbody->GetActor()->setGlobalPose(PhysXManager::MatrixToPxTransform(m_worldMatrix));
		}
	}
	if (auto mesh = GetComponentOfType<MeshComponent>())
	{
		mesh->SyncActorToOwner();
	}
	if (auto brush = GetComponentOfType<BrushComponent>())
	{
		brush->SyncActorToOwner();
	}
	if (auto compound = GetComponentOfType<CompoundBodyComponent>())
	{
		compound->SyncActorToOwner();
	}
	// A script moving a vehicle teleports it (its actor would put the object back next frame)
	if (auto vehicle = GetComponentOfType<VehicleComponent>())
	{
		if (vehicle->GetActor())
		{
			vehicle->Teleport(m_worldMatrix);
		}
	}
}

void GameObject::SetRotation(const Math::Vector3& rotationInRadians)
{
	auto scale = m_worldMatrix.GetScale();
	auto position = m_worldMatrix.GetPosition();
	m_worldMatrix = Math::Matrix::MakeScale(scale) * Math::Matrix::MakeRotationX(rotationInRadians.x) * Math::Matrix::MakeRotationY(rotationInRadians.y) * Math::Matrix::MakeRotationZ(rotationInRadians.z);
	m_worldMatrix.SetPosition(position);
	UpdateTransform();
	SyncPhysicsActors();
}

void GameObject::SetLocalRotation(const Math::Vector3& rotationInRadians)
{
	auto scale = m_localMatrix.GetScale();
	auto position = m_localMatrix.GetPosition();
	m_localMatrix = Math::Matrix::MakeScale(scale) * Math::Matrix::MakeRotationX(rotationInRadians.x) * Math::Matrix::MakeRotationY(rotationInRadians.y) * Math::Matrix::MakeRotationZ(rotationInRadians.z);
	m_localMatrix.SetPosition(position);
	if (GetParent())
	{
		m_worldMatrix = m_localMatrix * GetParentMatrix();
	}
	UpdateTransform();
	SyncPhysicsActors();
}

void GameObject::Rotate(const Math::Vector3& rotationInRadians)
{
	// The decomposition keeps y in [-90, 90] degrees, so a yaw of 100 comes back as (180, 80, 180). Adding to y
	// there turns the wrong way and Rotate could never get past 90. (x + 180, 180 - y, z + 180) is the same
	// rotation, use whichever of the two has the smaller x and z
	Math::Vector3 current = m_worldMatrix.GetRotationXYZInRads();
	const auto wrap = [](float angle) { return angle > Math::PI ? angle - Math::TwoPI : (angle < -Math::PI ? angle + Math::TwoPI : angle); };
	const Math::Vector3 alternative(wrap(current.x + Math::PI), wrap(Math::PI - current.y), wrap(current.z + Math::PI));
	if (std::abs(alternative.x) + std::abs(alternative.z) < std::abs(current.x) + std::abs(current.z))
	{
		current = alternative;
	}
	Math::Vector3 newRotation = current + rotationInRadians;

	newRotation.x = fmodf(newRotation.x, Math::TwoPI);
	newRotation.y = fmodf(newRotation.y, Math::TwoPI);
	newRotation.z = fmodf(newRotation.z, Math::TwoPI);

	SetRotation(newRotation);
}

void GameObject::SetScale(const Math::Vector3& scale)
{
	auto position = m_worldMatrix.GetPosition();
	Math::Matrix rotation = m_worldMatrix;
	rotation.SetPosition(Math::Vector3(0.0f, 0.0f, 0.0f));
	rotation.OrthoNormalize();
	m_worldMatrix = Math::Matrix::MakeScale(scale) * rotation;
	m_worldMatrix.SetPosition(position);
	UpdateTransform();
}

Math::Vector3 GameObject::GetScale() const
{
	return m_worldMatrix.GetScale();
}

Math::Vector3 GameObject::GetFront() const
{
	return m_worldMatrix.GetFront();
}

Math::Vector3 GameObject::GetLeft() const
{
	return m_worldMatrix.GetLeft();
}

Math::Vector3 GameObject::GetUp() const
{
	return m_worldMatrix.GetUp();
}

Math::Vector3 GameObject::GetRotation()
{
	return m_worldMatrix.GetRotationXYZInRads();
}

Math::Vector3 GameObject::GetLocalRotation()
{
	return m_localMatrix.GetRotationXYZInRads();
}

void GameObject::SetWorldMatrixNoUpdate(const Math::Matrix& worldMatrix)
{
	m_worldMatrix = worldMatrix;
}

void GameObject::SetLocalMatrixNoUpdate(const Math::Matrix& localMatrix)
{
	m_localMatrix = localMatrix;
}



const Math::Vector3& GameObject::GetPosition()
{
	//m_worldMatrix.data
	return *reinterpret_cast<Math::Vector3*>(&m_worldMatrix.data[3][0]);
}

const Math::Vector3& GameObject::GetLocalPosition()
{
	//m_worldMatrix.data
	return *reinterpret_cast<Math::Vector3*>(&m_localMatrix.data[3][0]);
}

void GameObject::SetParent(GameObject* newParent)
{
	if (newParent != m_parent)
	{
		m_parentBone.clear();
	}
	if (m_parent)
	{
		m_parent->RemoveChild(this);
	}

	if (newParent)
	{
		newParent->AddChild(this);
	}
	m_parent = newParent;

	UpdateLocalMatrix();
	// Put under a disabled group it is off too, taken out of one it comes back
	RefreshEnabledInHierarchy();
}

void GameObject::DestroyOnReset()
{
	m_shouldDestroyOnReset = true;
}

bool GameObject::ShouldDestroyOnReset() const
{
	return m_shouldDestroyOnReset;
}

void GameObject::SetActive(bool active)
{
	for (auto* child : m_children)
	{
		child->SetActive(active);
	}
	if (m_active == active)
	{
		return;
	}
	const bool wasActive = IsActive();
	m_active = active;
	NotifyActiveChanged(wasActive);
}

void GameObject::SetEnabled(bool enabled)
{
	if (m_enabled == enabled)
	{
		return;
	}
	m_enabled = enabled;
	RefreshEnabledInHierarchy();
}

void GameObject::RefreshEnabledInHierarchy()
{
	const bool wasActive = IsActive();
	m_enabledInHierarchy = m_enabled && (m_parent == nullptr || m_parent->m_enabledInHierarchy);
	NotifyActiveChanged(wasActive);
	for (GameObject* child : m_children)
	{
		child->RefreshEnabledInHierarchy();
	}
}

void GameObject::NotifyActiveChanged(bool wasActive)
{
	const bool active = IsActive();
	if (active == wasActive)
	{
		return;
	}
	// Copy, a component may change the list
	const auto components = m_components;
	for (const auto& component : components)
	{
		component->OnActiveChanged(active);
	}
}

void GameObject::RemoveComponent(std::shared_ptr<Component> component)
{
	auto it = std::find_if(m_components.begin(), m_components.end(),
		[&](std::shared_ptr<Component> p) { return p.get() == component.get(); });

	AssertAndReturn(it != m_components.end(), "Could not remove component!", return);
	m_components.erase(it);

}

void GameObject::AddComponent(std::shared_ptr<Component> component)
{
	Assert(component != nullptr, "Tried to add a null component");
	m_components.push_back(component);
}

void GameObject::Start()
{
#ifdef EDITOR
	m_initialLocalMatrix = m_localMatrix;
	m_initialWorldMatrix = m_worldMatrix;
	m_hasInitialParent = true;
	m_initialParent = m_parent;
	m_initialParentBone = m_parentBone;
	m_initialEnabled = m_enabled;
	m_initialChildIndex = 0;
	if (m_parent)
	{
		const auto& siblings = m_parent->m_children;
		m_initialChildIndex = std::find(siblings.begin(), siblings.end(), this) - siblings.begin();
	}
#endif
}

void GameObject::Reset()
{
#ifdef EDITOR
	// Back under the parent it had when the game started, at the same place among its children. Before objects spawned
	// while playing are destroyed (ObjectManager::Reset), so a scene object a script attached to one isn't destroyed
	// with it. Spawned objects were never started and go anyway
	if (m_hasInitialParent && !m_shouldDestroyOnReset)
	{
		const auto findIndex = [this](const std::vector<GameObject*>& siblings)
		{
			return static_cast<size_t>(std::find(siblings.begin(), siblings.end(), this) - siblings.begin());
		};
		if (m_parent != m_initialParent || (m_parent && findIndex(m_parent->m_children) != m_initialChildIndex))
		{
			if (m_parent)
			{
				auto& siblings = m_parent->m_children;
				siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
			}
			m_parent = m_initialParent;
			if (m_parent)
			{
				auto& siblings = m_parent->m_children;
				siblings.insert(siblings.begin() + std::min(m_initialChildIndex, siblings.size()), this);
			}
		}
		m_parentBone = m_initialParentBone;
		// What objects inherit from their parents is recomputed once every object is reset (ObjectManager::Reset)
		m_enabled = m_initialEnabled;
	}
	// Restore both matrices directly, recomputing the local matrix here would use the parent's
	// current (not yet reset) world matrix and corrupt the hierarchy depending on the reset order
	m_localMatrix = m_initialLocalMatrix;
	m_worldMatrix = m_initialWorldMatrix;
#endif
}

void GameObject::AddChild(GameObject* gameObject)
{
	m_children.push_back(gameObject);
	gameObject->m_parent = this;
	gameObject->UpdateLocalMatrix();
}

void GameObject::RemoveChild(GameObject* gameObject)
{
	auto it = std::find_if(m_children.begin(), m_children.end(),
		[&](GameObject* p) { return p->GetId() == gameObject->GetId(); });

	AssertAndReturn(it != m_children.end(), "Could not remove child!", return);

	m_children.erase(it);
}



CharacterControllerComponent* GameObject::GetCharacterControllerComponent() const
{
	return GetComponentOfType<CharacterControllerComponent>().get();
}

AudioSourceComponent* GameObject::GetAudioSourceComponent() const
{
	return GetComponentOfType<AudioSourceComponent>().get();
}

NavmeshActorComponent* GameObject::GetNavmeshActorComponent() const
{
	return GetComponentOfType<NavmeshActorComponent>().get();
}

RigidbodyComponent* GameObject::GetRigidbodyComponent() const
{
	return GetComponentOfType<RigidbodyComponent>().get();
}

MeshComponent* GameObject::GetMeshComponent() const
{
	return GetComponentOfType<MeshComponent>().get();
}

AnimatorComponent* GameObject::GetAnimatorComponent() const
{
	return GetComponentOfType<AnimatorComponent>().get();
}

RagdollComponent* GameObject::GetRagdollComponent() const
{
	return GetComponentOfType<RagdollComponent>().get();
}

VehicleComponent* GameObject::GetVehicleComponent() const
{
	return GetComponentOfType<VehicleComponent>().get();
}

GrabbableComponent* GameObject::GetGrabbableComponent() const
{
	return GetComponentOfType<GrabbableComponent>().get();
}

GrabberComponent* GameObject::GetGrabberComponent() const
{
	return GetComponentOfType<GrabberComponent>().get();
}

ArmIKComponent* GameObject::GetArmIKComponent() const
{
	return GetComponentOfType<ArmIKComponent>().get();
}

LightComponent* GameObject::GetLightComponent() const
{
	return GetComponentOfType<LightComponent>().get();
}

void GameObject::SetName(const std::string& name)
{
	m_name = name;
}
/*
void GameObject::Translate(const Math::Vector3& position, const Math::Vector4& quat)
{
	m_worldMatrix = m_worldMatrix.MakeIdentity();

	if (quat.x != 0 || quat.y != 0 || quat.z != 0)
	{
		float angle = 2 * acos(quat.w);
		Math::Vector4 axis = quat / sqrt(1.0f - quat.w * quat.w);

		Math::Matrix matrixRotation = Math::Matrix::MakeRotationAA(Math::Vector3(axis.x, axis.y, axis.z), angle);
		m_worldMatrix = m_worldMatrix * matrixRotation;
	}

	m_worldMatrix = m_worldMatrix * m_worldMatrix.MakeTranslation(position);
	UpdateTransform();
}
*/
void GameObject::UpdateLocalMatrix()
{
	if (m_parent)
	{
		// Evaluating the parent's skeleton moves the objects attached to it, this one included
		const Math::Matrix worldMatrix = m_worldMatrix;
		const Math::Matrix parentMatrix = GetParentMatrix();
		m_worldMatrix = worldMatrix;
		m_localMatrix = worldMatrix * parentMatrix.GetInverse();
	}
	else
	{
		m_localMatrix = m_worldMatrix;
	}
}

GameObject* GameObject::GetRootGameObject()
{
	if (m_parent)
	{
		return m_parent->GetRootGameObject();
	}
	return this;
}

unsigned long long GameObject::GetId() const
{
	return m_id;
}
bool GameObject::IsPrefab() const
{
	return m_prefab != nullptr;
}

bool GameObject::IsPartOfPrefabHierarchy()
{
	if (IsPrefab())
	{
		return true;
	}

	if (GetParent())
	{
		return GetParent()->IsPartOfPrefabHierarchy();
	}

	return false;
}

GameObject* GameObject::GetPrefabInstanceRoot()
{
	for (GameObject* gameObject = this; gameObject != nullptr; gameObject = gameObject->GetParent())
	{
		if (gameObject->IsPrefab())
		{
			return gameObject;
		}
	}
	return nullptr;
}

bool GameObject::HasGameObjectInParentHierarchy(GameObject* gameObject)
{
	if (GetParent() == gameObject)
	{
		return true;
	}

	if (GetParent())
	{
		return GetParent()->HasGameObjectInParentHierarchy(gameObject);
	}

	return false;
}

void GameObject::UpdateTransform()
{
	UpdateLocalMatrix();
	UpdateChildrenGlobalMatrix();
}


void GameObject::UpdateChildrenGlobalMatrix()
{
	for (auto& child : GetChildren())
	{
		child->FollowParent();
	}
}

void GameObject::SetParentBone(const std::string& bone, bool keepWorld)
{
	m_parentBone = bone;
	if (keepWorld)
	{
		UpdateLocalMatrix();
	}
	else
	{
		FollowParent();
	}
}

Math::Matrix GameObject::GetParentMatrix()
{
	if (!m_parent)
	{
		return Math::Matrix();
	}
	if (!m_parentBone.empty())
	{
		Math::Matrix boneMatrix;
		auto mesh = m_parent->GetComponentOfType<MeshComponent>();
		if (mesh && mesh->GetBoneModelMatrix(m_parentBone, boneMatrix))
		{
			return boneMatrix * m_parent->GetWorldMatrix();
		}
	}
	return m_parent->GetWorldMatrix();
}

void GameObject::FollowParent()
{
	if (m_parent)
	{
		m_worldMatrix = m_localMatrix * GetParentMatrix();
	}
	UpdateChildrenGlobalMatrix();
}
