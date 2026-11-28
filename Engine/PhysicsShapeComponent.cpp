#include "PhysicsShapeComponent.h"
#include "RigidbodyComponent.h"
#include "src/IMGUI/imgui.h"

#include "MeshComponent.h"
#include "Model.h"
#include "TerrainComponent.h"
#include "GameObject.h"
#include "Logger.h"
#include "iRender.h"

PhysicsShapeComponent::PhysicsShapeComponent(GameObject* owner) 
	: Component(owner)
	, m_shape(nullptr)
{
	SetShape(PhysXManager::PhysicsShape::Box);
}

PhysicsShapeComponent::PhysicsShapeComponent(GameObject* owner, PhysicsShapeComponent* physicsShapeComponent)
	: Component(owner)
	, m_shape(nullptr)
{
	SetShape(physicsShapeComponent->GetShapeType());
}

PhysicsShapeComponent::~PhysicsShapeComponent()
{
	if (m_shape)
	{
		m_shape->release();
		m_shape = nullptr;
	}
}

void PhysicsShapeComponent::Start()
{
	if (GetClosestActorInHierarchy(m_owner) == nullptr)
	{
		Logger::Error("Physics shape object: {} does not have a rigidbody component in its hierarchy!", m_owner->GetName());
	}
}

Json::Object PhysicsShapeComponent::SaveComponent()
{
	Json::Object object;

	object.emplace("Shape Type", (int)GetShapeType());

	return std::move(object);
}

void PhysicsShapeComponent::LoadComponent(const rapidjson::Value& object)
{
	SetShape(static_cast<PhysXManager::PhysicsShape>(object["Shape Type"].GetInt()));
}
#ifdef EDITOR
void PhysicsShapeComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}

	// Mirrors how RigidbodyComponent sizes the shapes, centered on the owner
	const auto& matrix = m_owner->GetWorldMatrix();
	const Math::Vector3 position = matrix.GetPosition();
	Math::Vector3 halfExtents = matrix.GetScale();
	if (auto meshComp = m_owner->GetComponentOfType<MeshComponent>(); meshComp && meshComp->GetMesh())
	{
		halfExtents = (meshComp->GetMesh()->GetBoundingBoxMax() * 0.5f - meshComp->GetMesh()->GetBoundingBoxMin() * 0.5f) * matrix.GetScale();
	}

	const Math::Vector4 color(0.45f, 0.9f, 0.45f, 1.0f);
	switch (m_selectedShapeType)
	{
	case PhysXManager::PhysicsShape::Box:
		Render::DrawWireBox(position, -matrix.GetLeft(), matrix.GetUp(), matrix.GetFront(), halfExtents, color);
		break;
	case PhysXManager::PhysicsShape::Sphere:
		Render::DrawWireSphere(position, std::max({ halfExtents.x, halfExtents.y, halfExtents.z }), color);
		break;
	default:
		// Mesh shapes follow the mesh itself, which already gets an outline
		break;
	}
}

void PhysicsShapeComponent::ComponentEditor()
{
	if (ImGui::BeginCombo("Shape", PhysXManager::PhysicsShapeToString.find(m_selectedShapeType)->second.c_str()))
	{
		ImGui::Separator();
		for (const auto& [ShapeType, ShapeName] : PhysXManager::PhysicsShapeToString)
		{
			bool isSelected = ShapeType == m_selectedShapeType;
			if (ImGui::Selectable(ShapeName.c_str(), isSelected))
			{
				SetShape(ShapeType);
			}
		}
		ImGui::EndCombo();
	}
}
#endif // DEBUG

void PhysicsShapeComponent::SetShape(PhysXManager::PhysicsShape shapeType)
{
	m_selectedShapeType = shapeType;
}

GameObject* PhysicsShapeComponent::GetClosestActorInHierarchy(GameObject* gameObject)
{
	if (auto rigidComp = gameObject->GetComponentOfType<RigidbodyComponent>())
	{
		return gameObject;
	}
	
	if (gameObject->GetParent())
	{
		return GetClosestActorInHierarchy(gameObject->GetParent());
	}

	return nullptr;
}
