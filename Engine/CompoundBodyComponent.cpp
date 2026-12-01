#include "CompoundBodyComponent.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "VehicleComponent.h"
#include "PhysXManager.h"
#include "Model.h"
#include "Logger.h"
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#endif
#include <algorithm>
#include <cstring>
#include <functional>
#include <vector>

using namespace physx;

namespace
{
	Math::Matrix ToMatrix(const PxTransform& transform)
	{
		const PxMat44 matrix(transform);
		Math::Matrix result;
		std::memcpy(result.data, &matrix, sizeof(PxMat44));
		return result;
	}

	// The meshes that become parts: the object's own and its descendants', not below another compound body or a
	// vehicle, only physics types that collide as bodies
	void CollectParts(GameObject* root, std::vector<MeshComponent*>& parts)
	{
		std::function<void(GameObject*)> visit = [&](GameObject* object)
		{
			if (!object->IsActive())
			{
				return;
			}
			if (object != root && (object->GetComponentOfType<CompoundBodyComponent>() || object->GetComponentOfType<VehicleComponent>()))
			{
				return;
			}
			if (auto mesh = object->GetComponentOfType<MeshComponent>())
			{
				const int type = mesh->GetPhysicsType();
				if (mesh->GetMesh() && !mesh->IsTrigger() && (type == PhysXManager::PhysicsType::StaticActor || type == PhysXManager::PhysicsType::DynamicActor))
				{
					parts.push_back(mesh.get());
				}
			}
			for (GameObject* child : object->GetChildren())
			{
				visit(child);
			}
		};
		visit(root);
	}
}

CompoundBodyComponent::CompoundBodyComponent(GameObject* owner) : Component(owner)
{
}

CompoundBodyComponent::CompoundBodyComponent(GameObject* owner, CompoundBodyComponent* other) : Component(owner)
{
	m_settings = other->m_settings;
}

CompoundBodyComponent::~CompoundBodyComponent()
{
	ReleaseActor();
}

CompoundBodyComponent* CompoundBodyComponent::FindFor(GameObject* object)
{
	for (GameObject* current = object; current; current = current->GetParent())
	{
		if (auto compound = current->GetComponentOfType<CompoundBodyComponent>())
		{
			return compound.get();
		}
		// A vehicle in between collects its own body
		if (current != object && current->GetComponentOfType<VehicleComponent>())
		{
			return nullptr;
		}
	}
	return nullptr;
}

void CompoundBodyComponent::ReleaseActor()
{
	if (m_actor == nullptr)
	{
		return;
	}
	if (!PhysXManager::IsShutDown())
	{
		PhysXManager::GetInstance()->UnregisterInterpolatedBody(static_cast<Physics::InterpolatedBody*>(this));
		if (m_actor->getScene())
		{
			m_actor->getScene()->removeActor(*m_actor);
		}
		m_actor->release();
	}
	m_actor = nullptr;
}

void CompoundBodyComponent::Start()
{
	ReleaseActor();
	m_initialWorld = m_owner->GetWorldMatrix();
	m_started = true;
	m_partCount = 0;

	std::vector<MeshComponent*> parts;
	CollectParts(m_owner, parts);
	if (parts.empty())
	{
		Logger::Warning("Compound Body {}: no mesh on it or below it collides (physics type Static or Dynamic), it has no body", m_owner->GetName());
		return;
	}

	PhysXManager* physX = PhysXManager::GetInstance();
	const PxTransform rootPose = PhysXManager::MatrixToPxTransform(m_owner->GetWorldMatrix());
	PxRigidDynamic* actor = physX->GetPhysics()->createRigidDynamic(rootPose);
	actor->userData = m_owner;
	std::vector<PxReal> masses;
	float partMassSum = 0.0f;
	for (MeshComponent* part : parts)
	{
		const Math::Matrix& world = part->GetOwner()->GetWorldMatrix();
		// The part's hull at its scale, placed in the root's frame (scale left out, it is in the hull's mesh scale)
		PxShape* shape = physX->CreateConvexTriangleShape(part->GetMesh(), world.GetScale());
		if (shape == nullptr)
		{
			Logger::Warning("Compound Body {}: PhysX couldn't cook the hull of {}, it is left out", m_owner->GetName(), part->GetOwner()->GetName());
			continue;
		}
		shape->setLocalPose(rootPose.getInverse() * PhysXManager::MatrixToPxTransform(world));
		PxFilterData query;
		query.word0 = 1; // Game ray casts
		shape->setQueryFilterData(query);
		actor->attachShape(*shape);
		shape->release();
		masses.push_back(std::max(part->GetMass(), 0.001f));
		partMassSum += masses.back();
		m_partCount++;
	}
	if (m_partCount == 0)
	{
		actor->release();
		return;
	}
	// Each part weighs its mesh's Mass; Mass here scales them to that total
	if (m_settings.Mass > 0.0f)
	{
		for (PxReal& mass : masses)
		{
			mass *= m_settings.Mass / partMassSum;
		}
	}
	PxRigidBodyExt::setMassAndUpdateInertia(*actor, masses.data(), static_cast<PxU32>(masses.size()));
	actor->setLinearDamping(std::max(m_settings.LinearDamping, 0.0f));
	actor->setAngularDamping(std::max(m_settings.AngularDamping, 0.0f));
	actor->setSolverIterationCounts(8, 2);
	actor->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, m_settings.Kinematic);
	physX->GetScene()->addActor(*actor);
	m_actor = actor;
	if (!m_owner->IsActive())
	{
		PhysXManager::SetActorInScene(m_actor, false);
	}
	m_hasPreviousPose = false;
	m_wasAwake = true;
	physX->RegisterInterpolatedBody(static_cast<Physics::InterpolatedBody*>(this));
}

void CompoundBodyComponent::Reset()
{
	ReleaseActor();
	if (m_started)
	{
		m_owner->SetWorldMatrix(m_initialWorld);
		m_started = false;
	}
	m_partCount = 0;
}

void CompoundBodyComponent::OnActiveChanged(bool active)
{
	PhysXManager::SetActorInScene(m_actor, active);
}

void CompoundBodyComponent::SyncActorToOwner()
{
	if (m_actor == nullptr)
	{
		return;
	}
	const PxTransform pose = PhysXManager::MatrixToPxTransform(m_owner->GetWorldMatrix());
	if (m_settings.Kinematic)
	{
		m_actor->setKinematicTarget(pose);
		return;
	}
	m_actor->setGlobalPose(pose);
	m_hasPreviousPose = false;
}

void CompoundBodyComponent::CapturePreviousPose()
{
	if (m_actor == nullptr)
	{
		return;
	}
	const PxTransform pose = m_actor->getGlobalPose();
	const float values[7] = { pose.q.x, pose.q.y, pose.q.z, pose.q.w, pose.p.x, pose.p.y, pose.p.z };
	std::copy(values, values + 7, m_previousPose);
	m_hasPreviousPose = true;
}

void CompoundBodyComponent::WriteInterpolatedPose(float alpha)
{
	if (m_actor == nullptr || m_settings.Kinematic || !m_owner->IsActive())
	{
		return;
	}
	// Once more after falling asleep, so the last step's pose is drawn
	const bool awake = !m_actor->isSleeping();
	if (!awake && !m_wasAwake)
	{
		return;
	}
	m_wasAwake = awake;
	PxTransform pose = m_actor->getGlobalPose();
	if (m_hasPreviousPose && alpha < 1.0f)
	{
		const PxTransform previous(PxVec3(m_previousPose[4], m_previousPose[5], m_previousPose[6]), PxQuat(m_previousPose[0], m_previousPose[1], m_previousPose[2], m_previousPose[3]));
		pose = PxTransform(previous.p + (pose.p - previous.p) * alpha, PxSlerp(alpha, previous.q, pose.q).getNormalized());
	}
	m_owner->SetWorldMatrix(Math::Matrix::MakeScale(m_owner->GetWorldMatrix().GetScale()) * ToMatrix(pose));
}

float CompoundBodyComponent::GetMass() const
{
	return m_actor ? m_actor->getMass() : 0.0f;
}

Math::Vector3 CompoundBodyComponent::GetLinearVelocity() const
{
	return m_actor ? PhysXManager::PxVector3ToVector3(m_actor->getLinearVelocity()) : Math::Vector3(0.0f, 0.0f, 0.0f);
}

void CompoundBodyComponent::SetLinearVelocity(const Math::Vector3& velocity)
{
	if (m_actor && !m_settings.Kinematic)
	{
		m_actor->setLinearVelocity(PhysXManager::Vector3ToPxVector3(velocity));
	}
}

Math::Vector3 CompoundBodyComponent::GetAngularVelocity() const
{
	return m_actor ? PhysXManager::PxVector3ToVector3(m_actor->getAngularVelocity()) : Math::Vector3(0.0f, 0.0f, 0.0f);
}

void CompoundBodyComponent::AddImpulse(const Math::Vector3& impulse)
{
	if (m_actor && !m_settings.Kinematic)
	{
		m_actor->addForce(PhysXManager::Vector3ToPxVector3(impulse), PxForceMode::eIMPULSE);
	}
}

void CompoundBodyComponent::AddImpulseAtPosition(const Math::Vector3& impulse, const Math::Vector3& position)
{
	if (m_actor && !m_settings.Kinematic)
	{
		PxRigidBodyExt::addForceAtPos(*m_actor, PhysXManager::Vector3ToPxVector3(impulse), PhysXManager::Vector3ToPxVector3(position), PxForceMode::eIMPULSE);
	}
}

Json::Object CompoundBodyComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Mass", m_settings.Mass);
	object.emplace("LinearDamping", m_settings.LinearDamping);
	object.emplace("AngularDamping", m_settings.AngularDamping);
	object.emplace("Kinematic", m_settings.Kinematic);
	return object;
}

void CompoundBodyComponent::LoadComponent(const rapidjson::Value& object)
{
	auto number = [&](const char* name, float& value)
	{
		if (object.HasMember(name) && object[name].IsNumber()) value = object[name].GetFloat();
	};
	number("Mass", m_settings.Mass);
	number("LinearDamping", m_settings.LinearDamping);
	number("AngularDamping", m_settings.AngularDamping);
	if (object.HasMember("Kinematic") && object["Kinematic"].IsBool())
	{
		m_settings.Kinematic = object["Kinematic"].GetBool();
	}
}

#ifdef EDITOR
void CompoundBodyComponent::ComponentEditor()
{
	ImGui::TextWrapped("One simulated body made of this object's mesh and every mesh below it (physics type Static or Dynamic): "
		"they collide as its parts, the whole thing moves as one. Add a Grabbable Component to pick it up.");
	std::vector<MeshComponent*> parts;
	CollectParts(m_owner, parts);
	float sum = 0.0f;
	for (MeshComponent* part : parts)
	{
		sum += part->GetMass();
	}
	if (parts.empty())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "No part: give this object or its children meshes with physics type Static or Dynamic");
	}
	else
	{
		ImGui::Text("%d parts, %.1f kg together (their mesh components' Mass)", static_cast<int>(parts.size()), sum);
	}
	ImGui::DragFloat("Mass", &m_settings.Mass, 0.1f, 0.0f, 100000.0f, m_settings.Mass > 0.0f ? "%.1f kg" : "parts' sum");
	ImGui::SetItemTooltip("Total mass, 0 = the parts' masses added up. Each part keeps its share, so the center of mass is where the weight is");
	ImGui::DragFloat("Linear Damping", &m_settings.LinearDamping, 0.01f, 0.0f, 10.0f, "%.2f");
	ImGui::DragFloat("Angular Damping", &m_settings.AngularDamping, 0.01f, 0.0f, 10.0f, "%.2f");
	ImGui::Checkbox("Kinematic", &m_settings.Kinematic);
	ImGui::SetItemTooltip("Moved by scripts only (SetPosition / SetTransform), it pushes bodies but nothing pushes it");
	if (m_actor)
	{
		ImGui::Text("Playing: %d parts, %.1f kg", m_partCount, GetMass());
	}
}
#endif
