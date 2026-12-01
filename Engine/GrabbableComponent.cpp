#include "GrabbableComponent.h"
#include "GrabberComponent.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "RigidbodyComponent.h"
#include "TreeCutting.h"
#include "VehicleComponent.h"
#include "CompoundBodyComponent.h"
#include "PhysXManager.h"
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#endif

using namespace physx;

GrabbableComponent::GrabbableComponent(GameObject* owner) : Component(owner)
{
}

GrabbableComponent::GrabbableComponent(GameObject* owner, GrabbableComponent*) : Component(owner)
{
}

GrabbableComponent::~GrabbableComponent()
{
	ReleaseFromHolder();
}

void GrabbableComponent::ReleaseFromHolder()
{
	if (m_holder)
	{
		m_holder->Release();
		m_holder = nullptr;
	}
}

void GrabbableComponent::Reset()
{
	ReleaseFromHolder();
}

void GrabbableComponent::OnActiveChanged(bool active)
{
	if (!active)
	{
		ReleaseFromHolder();
	}
}

PxRigidDynamic* GrabbableComponent::GetBody() const
{
	PxRigidActor* actor = nullptr;
	if (auto mesh = m_owner->GetComponentOfType<MeshComponent>())
	{
		if (!mesh->IsKinematic() && !mesh->IsTrigger())
		{
			actor = mesh->GetActor();
		}
	}
	if (actor == nullptr)
	{
		if (auto rigidbody = m_owner->GetComponentOfType<RigidbodyComponent>())
		{
			actor = rigidbody->GetActor();
		}
	}
	if (actor == nullptr)
	{
		// Several meshes as one body (a basket of cubes)
		if (auto compound = m_owner->GetComponentOfType<CompoundBodyComponent>())
		{
			actor = compound->GetActor();
		}
	}
	if (actor == nullptr)
	{
		// A vehicle (cart, carriage...): its own actor, which exists while playing
		if (auto vehicle = m_owner->GetComponentOfType<VehicleComponent>())
		{
			actor = vehicle->GetActor();
		}
	}
	if (actor == nullptr)
	{
		// Logs of a cut tree own their body
		if (auto piece = m_owner->GetComponentOfType<TreePieceComponent>(); piece && !piece->IsStump())
		{
			actor = piece->GetActor();
		}
	}
	PxRigidDynamic* body = actor ? actor->is<PxRigidDynamic>() : nullptr;
	if (body == nullptr || (body->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC) || body->getScene() == nullptr)
	{
		return nullptr;
	}
	return body;
}

float GrabbableComponent::GetMass() const
{
	if (PxRigidDynamic* body = GetBody())
	{
		return body->getMass();
	}
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	return mesh ? mesh->GetMass() : 0.0f;
}

#ifdef EDITOR
void GrabbableComponent::ComponentEditor()
{
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	if (mesh && mesh->GetPhysicsType() == static_cast<int>(PhysXManager::PhysicsType::DynamicActor) && !mesh->IsKinematic())
	{
		ImGui::TextWrapped("A Grabber Component can pick this up. Its mass (%.1f kg, set on the mesh component) decides how it handles.", mesh->GetMass());
	}
	else if (m_owner->GetComponentOfType<CompoundBodyComponent>())
	{
		ImGui::TextWrapped("A Grabber Component can pick up the whole compound body (its parts' masses together).");
	}
	else if (m_owner->GetComponentOfType<VehicleComponent>())
	{
		ImGui::TextWrapped("A Grabber Component can pick this vehicle up or, heavier than its Max Mass, drag it. While held it rolls freely (no brakes, neutral).");
	}
	else if (!m_owner->GetComponentOfType<RigidbodyComponent>() && !m_owner->GetComponentOfType<TreePieceComponent>())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Needs a simulated body: mesh physics type Dynamic, not kinematic");
	}
	if (IsHeld())
	{
		ImGui::Text("Held by %s", m_holder->GetOwner()->GetName().c_str());
	}
}
#endif
