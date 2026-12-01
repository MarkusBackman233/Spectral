#include "VehicleComponent.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "CharacterControllerComponent.h"
#include "GrabbableComponent.h"
#include "Model.h"
#include "Logger.h"
#include "iRender.h"
#include "src/External/PhysXVehicle/EngineDrivetrain.h"
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#endif
#include <algorithm>
#include <cmath>
#include <cctype>

using namespace physx;
using namespace snippetvehicle;

namespace
{
	const float Gravity = 9.81f;

	Math::Matrix ToMatrix(const PxTransform& transform)
	{
		PxMat44 pxMatrix(transform);
		return *reinterpret_cast<Math::Matrix*>(&pxMatrix);
	}

	// A point through a row-vector matrix
	Math::Vector3 TransformPoint(const Math::Matrix& m, const Math::Vector3& p)
	{
		return Math::Vector3(
			p.x * m.data[0][0] + p.y * m.data[1][0] + p.z * m.data[2][0] + m.data[3][0],
			p.x * m.data[0][1] + p.y * m.data[1][1] + p.z * m.data[2][1] + m.data[3][1],
			p.x * m.data[0][2] + p.y * m.data[1][2] + p.z * m.data[2][2] + m.data[3][2]);
	}

	PxVec3 ToPx(const Math::Vector3& v) { return PxVec3(v.x, v.y, v.z); }

	std::string Lower(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	Math::Vector3 BoxInertia(float mass, const Math::Vector3& size)
	{
		return Math::Vector3(
			mass / 12.0f * (size.y * size.y + size.z * size.z),
			mass / 12.0f * (size.x * size.x + size.z * size.z),
			mass / 12.0f * (size.x * size.x + size.y * size.y));
	}

	// The model's box through a matrix, as min / max in the matrix's target space
	void TransformedBounds(const Model& model, const Math::Matrix& matrix, Math::Vector3& outMin, Math::Vector3& outMax)
	{
		const Math::Vector3 a = model.GetBoundingBoxMin();
		const Math::Vector3 b = model.GetBoundingBoxMax();
		for (int i = 0; i < 8; i++)
		{
			const Math::Vector3 corner((i & 1) ? b.x : a.x, (i & 2) ? b.y : a.y, (i & 4) ? b.z : a.z);
			const Math::Vector3 p = TransformPoint(matrix, corner);
			outMin = Math::Vector3(std::min(outMin.x, p.x), std::min(outMin.y, p.y), std::min(outMin.z, p.z));
			outMax = Math::Vector3(std::max(outMax.x, p.x), std::max(outMax.y, p.y), std::max(outMax.z, p.z));
		}
	}
}

// The sample's engine drive vehicle with anti-roll bars between the two wheels of each axle
class SpectralVehicle : public EngineDriveVehicle
{
public:
	PxVehicleAntiRollForceParams AntiRoll[PxVehicleLimits::eMAX_NB_AXLES];
	PxU32 AntiRollCount = 0;
	PxVehicleAntiRollTorque AntiRollTorque;
	PxVehiclePhysXSimulationContext Context;
	// Pose before the last step, for drawing between steps
	PxTransform PreviousPose = PxTransform(PxIdentity);
	PxTransform PreviousWheels[PxVehicleLimits::eMAX_NB_WHEELS];
	bool HasPrevious = false;

	void getDataForSuspensionComponent(
		const PxVehicleAxleDescription*& axleDescription,
		const PxVehicleRigidBodyParams*& rigidBodyParams,
		const PxVehicleSuspensionStateCalculationParams*& suspensionStateCalculationParams,
		PxVehicleArrayData<const PxReal>& steerResponseStates,
		const PxVehicleRigidBodyState*& rigidBodyState,
		PxVehicleArrayData<const PxVehicleWheelParams>& wheelParams,
		PxVehicleArrayData<const PxVehicleSuspensionParams>& suspensionParams,
		PxVehicleArrayData<const PxVehicleSuspensionComplianceParams>& suspensionComplianceParams,
		PxVehicleArrayData<const PxVehicleSuspensionForceParams>& suspensionForceParams,
		PxVehicleSizedArrayData<const PxVehicleAntiRollForceParams>& antiRollForceParams,
		PxVehicleArrayData<const PxVehicleRoadGeometryState>& wheelRoadGeomStates,
		PxVehicleArrayData<PxVehicleSuspensionState>& suspensionStates,
		PxVehicleArrayData<PxVehicleSuspensionComplianceState>& suspensionComplianceStates,
		PxVehicleArrayData<PxVehicleSuspensionForce>& suspensionForces,
		PxVehicleAntiRollTorque*& antiRollTorque) override
	{
		EngineDriveVehicle::getDataForSuspensionComponent(axleDescription, rigidBodyParams, suspensionStateCalculationParams,
			steerResponseStates, rigidBodyState, wheelParams, suspensionParams, suspensionComplianceParams, suspensionForceParams,
			antiRollForceParams, wheelRoadGeomStates, suspensionStates, suspensionComplianceStates, suspensionForces, antiRollTorque);
		if (AntiRollCount > 0)
		{
			antiRollForceParams.setDataAndCount(AntiRoll, AntiRollCount);
			antiRollTorque = &AntiRollTorque;
		}
	}

	void getDataForRigidBodyComponent(
		const PxVehicleAxleDescription*& axleDescription,
		const PxVehicleRigidBodyParams*& rigidBodyParams,
		PxVehicleArrayData<const PxVehicleSuspensionForce>& suspensionForces,
		PxVehicleArrayData<const PxVehicleTireForce>& tireForces,
		const PxVehicleAntiRollTorque*& antiRollTorque,
		PxVehicleRigidBodyState*& rigidBodyState) override
	{
		EngineDriveVehicle::getDataForRigidBodyComponent(axleDescription, rigidBodyParams, suspensionForces, tireForces, antiRollTorque, rigidBodyState);
		antiRollTorque = AntiRollCount > 0 ? &AntiRollTorque : nullptr;
	}
};

// Wheel ray casts see everything solid except the vehicle itself, light loose bodies (debris shouldn't lift a wheel,
// the body pushes it away), query only shapes (ragdoll hitboxes) and characters
class VehicleComponent::RoadFilter : public PxQueryFilterCallback
{
public:
	PxRigidActor* Self = nullptr;

	PxQueryHitType::Enum preFilter(const PxFilterData&, const PxShape* shape, const PxRigidActor* actor, PxHitFlags&) override
	{
		if (actor == Self || !(shape->getFlags() & PxShapeFlag::eSIMULATION_SHAPE))
		{
			return PxQueryHitType::eNONE;
		}
		if (const PxRigidDynamic* dynamic = actor->is<PxRigidDynamic>())
		{
			if (dynamic->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC)
			{
				const GameObject* owner = static_cast<const GameObject*>(actor->userData);
				if (owner && owner->GetComponentOfType<CharacterControllerComponent>())
				{
					return PxQueryHitType::eNONE;
				}
			}
			else if (dynamic->getMass() < 50.0f)
			{
				return PxQueryHitType::eNONE;
			}
		}
		return PxQueryHitType::eBLOCK;
	}

	PxQueryHitType::Enum postFilter(const PxFilterData&, const PxQueryHit&, const PxShape*, const PxRigidActor*) override
	{
		return PxQueryHitType::eBLOCK;
	}
};

VehicleComponent::VehicleComponent(GameObject* owner)
	: Component(owner)
	, m_roadFilter(std::make_unique<RoadFilter>())
{
}

VehicleComponent::VehicleComponent(GameObject* owner, VehicleComponent* other)
	: Component(owner)
	, m_settings(other->m_settings)
	, m_wheels(other->m_wheels)
	, m_roadFilter(std::make_unique<RoadFilter>())
{
}

VehicleComponent::~VehicleComponent()
{
	if (!PhysXManager::IsShutDown())
	{
		DestroyVehicle();
	}
}

GameObject* VehicleComponent::FindObject(const std::string& name) const
{
	std::vector<GameObject*> stack = m_owner->GetChildren();
	while (!stack.empty())
	{
		GameObject* object = stack.back();
		stack.pop_back();
		if (object->GetName() == name)
		{
			return object;
		}
		for (GameObject* child : object->GetChildren())
		{
			stack.push_back(child);
		}
	}
	return nullptr;
}

Math::Matrix VehicleComponent::GetVehicleFrame() const
{
	Math::Matrix frame = m_owner->GetWorldMatrix();
	frame.OrthoNormalize();
	return frame;
}

void VehicleComponent::AutoSetupWheels()
{
	m_wheels.clear();
	const Math::Matrix frameInverse = GetVehicleFrame().GetInverse();
	std::vector<std::pair<float, std::string>> found; // local z, name
	std::vector<GameObject*> stack = m_owner->GetChildren();
	while (!stack.empty())
	{
		GameObject* object = stack.back();
		stack.pop_back();
		if (Lower(object->GetName()).find("wheel") != std::string::npos)
		{
			found.emplace_back((object->GetWorldMatrix() * frameInverse).GetPosition().z, object->GetName());
			continue; // a wheel's own children (hub, bolts) aren't wheels
		}
		for (GameObject* child : object->GetChildren())
		{
			stack.push_back(child);
		}
	}
	if (found.empty())
	{
		return;
	}
	float minZ = found[0].first, maxZ = found[0].first;
	for (const auto& [z, name] : found)
	{
		minZ = std::min(minZ, z);
		maxZ = std::max(maxZ, z);
	}
	const float middle = (minZ + maxZ) * 0.5f;
	for (const auto& [z, name] : found)
	{
		Wheel wheel;
		wheel.Object = name;
		// Front axle steers, the rear one takes the handbrake. One axle only (a trike's single row): it steers
		wheel.Steer = maxZ - minZ < 0.1f || z > middle;
		wheel.Handbrake = maxZ - minZ >= 0.1f && z < middle;
		wheel.Drive = true;
		m_wheels.push_back(wheel);
	}
}

bool VehicleComponent::CreateVehicle()
{
	DestroyVehicle();
	PhysXManager* physXManager = PhysXManager::GetInstance();
	PxPhysics& physics = *physXManager->GetPhysics();

	if (m_wheels.empty())
	{
		AutoSetupWheels();
	}
	const Math::Matrix frame = GetVehicleFrame();
	const Math::Matrix frameInverse = frame.GetInverse();

	// Wheels: position, size and rest orientation in the vehicle frame
	struct WheelInfo
	{
		GameObject* Object;
		const Wheel* Settings;
		Math::Vector3 Center;
		float Radius;
		float HalfWidth;
		Math::Matrix Rest;
	};
	std::vector<WheelInfo> wheels;
	for (const Wheel& wheel : m_wheels)
	{
		GameObject* object = FindObject(wheel.Object);
		if (object == nullptr)
		{
			Logger::Warning("Vehicle {}: wheel object \"{}\" isn't under the vehicle, it is left out", m_owner->GetName(), wheel.Object);
			continue;
		}
		WheelInfo info{ object, &wheel };
		const Math::Matrix local = object->GetWorldMatrix() * frameInverse;
		info.Center = local.GetPosition();
		info.Rest = local;
		info.Rest.SetPosition(Math::Vector3(0.0f, 0.0f, 0.0f));
		info.Radius = 0.35f;
		info.HalfWidth = 0.12f;
		if (auto mesh = object->GetComponentOfType<MeshComponent>(); mesh && mesh->GetMesh())
		{
			Math::Vector3 low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
			TransformedBounds(*mesh->GetMesh(), info.Rest, low, high);
			info.Radius = std::max(high.y - low.y, high.z - low.z) * 0.5f;
			info.HalfWidth = (high.x - low.x) * 0.5f;
		}
		if (m_settings.WheelRadius > 0.0f) info.Radius = m_settings.WheelRadius;
		if (m_settings.WheelWidth > 0.0f) info.HalfWidth = m_settings.WheelWidth * 0.5f;
		info.Radius = std::max(info.Radius, 0.05f);
		info.HalfWidth = std::max(info.HalfWidth, 0.02f);
		wheels.push_back(info);
		if (wheels.size() == PxVehicleLimits::eMAX_NB_WHEELS)
		{
			break;
		}
	}
	if (wheels.empty())
	{
		Logger::Warning("Vehicle {} has no wheels: list them in the Vehicle component or name objects under it \"Wheel...\"", m_owner->GetName());
		return false;
	}
	bool anyDrive = false;
	for (const WheelInfo& wheel : wheels)
	{
		anyDrive |= wheel.Settings->Drive;
	}
	if (!anyDrive)
	{
		Logger::Warning("Vehicle {}: no wheel is driven, the vehicle can't move by itself", m_owner->GetName());
	}

	// Axles from front to back, wheels on an axle from +x to -x. PhysX wheel ids follow that order
	std::sort(wheels.begin(), wheels.end(), [](const WheelInfo& a, const WheelInfo& b)
	{
		if (std::fabs(a.Center.z - b.Center.z) > 0.3f) return a.Center.z > b.Center.z;
		return a.Center.x > b.Center.x;
	});
	std::vector<std::vector<PxU32>> axles;
	for (PxU32 i = 0; i < wheels.size(); i++)
	{
		if (axles.empty() || std::fabs(wheels[axles.back()[0]].Center.z - wheels[i].Center.z) > 0.3f)
		{
			axles.emplace_back();
		}
		axles.back().push_back(i);
	}

	// Body collision: meshes under the vehicle with physics type Vehicle, the wheels aside
	std::vector<PxShape*> shapes;
	Math::Vector3 bodyMin(FLT_MAX, FLT_MAX, FLT_MAX), bodyMax(-FLT_MAX, -FLT_MAX, -FLT_MAX);
	{
		std::vector<GameObject*> stack{ m_owner };
		while (!stack.empty())
		{
			GameObject* object = stack.back();
			stack.pop_back();
			const bool isWheel = std::any_of(wheels.begin(), wheels.end(), [&](const WheelInfo& w) { return w.Object == object; });
			if (isWheel)
			{
				continue;
			}
			auto mesh = object->GetComponentOfType<MeshComponent>();
			if (mesh && mesh->GetMesh() && mesh->GetPhysicsType() == PhysXManager::PhysicsType::VehicleActor)
			{
				const Math::Matrix local = object->GetWorldMatrix() * frameInverse;
				if (PxShape* shape = physXManager->CreateConvexTriangleShape(mesh->GetMesh(), object->GetWorldMatrix().GetScale()))
				{
					shape->setLocalPose(PhysXManager::MatrixToPxTransform(local));
					PxFilterData query;
					query.word0 = 1;
					shape->setQueryFilterData(query);
					shapes.push_back(shape);
					TransformedBounds(*mesh->GetMesh(), local, bodyMin, bodyMax);
				}
			}
			for (GameObject* child : object->GetChildren())
			{
				stack.push_back(child);
			}
		}
	}

	Math::Vector3 wheelMin(FLT_MAX, FLT_MAX, FLT_MAX), wheelMax(-FLT_MAX, -FLT_MAX, -FLT_MAX), wheelAverage(0.0f, 0.0f, 0.0f);
	float averageRadius = 0.0f;
	for (const WheelInfo& wheel : wheels)
	{
		wheelMin = Math::Vector3(std::min(wheelMin.x, wheel.Center.x), std::min(wheelMin.y, wheel.Center.y), std::min(wheelMin.z, wheel.Center.z));
		wheelMax = Math::Vector3(std::max(wheelMax.x, wheel.Center.x), std::max(wheelMax.y, wheel.Center.y), std::max(wheelMax.z, wheel.Center.z));
		wheelAverage = wheelAverage + wheel.Center;
		averageRadius += wheel.Radius;
	}
	wheelAverage = wheelAverage * (1.0f / wheels.size());
	averageRadius /= wheels.size();
	if (shapes.empty())
	{
		// A box over the wheels, so the vehicle still has a body to hit things with
		const Math::Vector3 half(std::max((wheelMax.x - wheelMin.x) * 0.5f, 0.4f), 0.35f, std::max((wheelMax.z - wheelMin.z) * 0.5f + averageRadius, 0.6f));
		const Math::Vector3 center((wheelMax.x + wheelMin.x) * 0.5f, wheelAverage.y + averageRadius * 0.5f + half.y, (wheelMax.z + wheelMin.z) * 0.5f);
		PxShape* shape = physXManager->CreateBoxShape(half);
		shape->setLocalPose(PxTransform(ToPx(center)));
		PxFilterData query;
		query.word0 = 1;
		shape->setQueryFilterData(query);
		shapes.push_back(shape);
		bodyMin = center - half;
		bodyMax = center + half;
		Logger::Warning("Vehicle {}: no mesh under it has physics type Vehicle, it collides with a box over its wheels", m_owner->GetName());
	}

	const float mass = std::max(m_settings.Mass, 10.0f);
	// Center of mass at wheel center height in the middle of the wheels: low enough not to roll over in turns
	const Math::Vector3 cmass = Math::Vector3(wheelAverage.x, wheelAverage.y, wheelAverage.z) + m_settings.CenterOfMassOffset;
	const Math::Vector3 size(std::max(bodyMax.x - bodyMin.x, 0.5f), std::max(bodyMax.y - bodyMin.y, 0.5f), std::max(bodyMax.z - bodyMin.z, 0.5f));

	m_vehicle = std::make_unique<SpectralVehicle>();
	SpectralVehicle& vehicle = *m_vehicle;
	BaseVehicleParams& base = vehicle.mBaseParams;
	const PxU32 wheelCount = static_cast<PxU32>(wheels.size());

	base.axleDescription.setToDefault();
	for (const auto& axle : axles)
	{
		base.axleDescription.addAxle(static_cast<PxU32>(axle.size()), axle.data());
	}
	base.frame.lngAxis = PxVehicleAxes::ePosZ;
	base.frame.latAxis = PxVehicleAxes::ePosX;
	base.frame.vrtAxis = PxVehicleAxes::ePosY;
	base.scale.scale = 1.0f;
	base.suspensionStateCalculationParams.suspensionJounceCalculationType = PxVehicleSuspensionJounceCalculationType::eRAYCAST;
	base.suspensionStateCalculationParams.limitSuspensionExpansionVelocity = false;
	base.rigidBodyParams.mass = mass;
	{
		// Per axis: the setting, or a solid box the size of the body
		const Math::Vector3 automatic = BoxInertia(mass, size);
		const Math::Vector3& wanted = m_settings.MomentOfInertia;
		base.rigidBodyParams.moi = PxVec3(
			wanted.x > 0.0f ? wanted.x : automatic.x,
			wanted.y > 0.0f ? wanted.y : automatic.y,
			wanted.z > 0.0f ? wanted.z : automatic.z);
	}

	std::vector<PxVec3> sprungCoordinates(wheelCount);
	std::vector<PxReal> sprungMasses(wheelCount, mass / wheelCount);
	for (PxU32 i = 0; i < wheelCount; i++)
	{
		sprungCoordinates[i] = ToPx(wheels[i].Center - cmass);
	}
	if (wheelCount > 1 && !PxVehicleComputeSprungMasses(wheelCount, sprungCoordinates.data(), mass, PxVehicleAxes::eNegY, sprungMasses.data()))
	{
		std::fill(sprungMasses.begin(), sprungMasses.end(), mass / wheelCount);
	}

	const float travel = std::max(m_settings.SuspensionTravel, 0.02f);
	float omega = 2.0f * PxPi * std::max(m_settings.SuspensionFrequency, 0.2f);
	// At rest the spring is compressed by g / omega^2, which has to stay inside the travel
	omega = std::max(omega, std::sqrt(Gravity / (0.8f * travel)));
	const float restJounce = Gravity / (omega * omega);
	const float autoBrake = (mass / wheelCount) * Gravity * averageRadius * 1.2f * std::max(m_settings.TireGrip, 0.1f);
	const float brakeTorque = m_settings.BrakeTorque > 0.0f ? m_settings.BrakeTorque : autoBrake;
	const float wheelMass = std::max(10.0f, mass * 0.012f);

	base.brakeResponseParams[0].maxResponse = brakeTorque;
	base.brakeResponseParams[1].maxResponse = brakeTorque * 2.0f;
	base.steerResponseParams.maxResponse = std::clamp(m_settings.MaxSteerAngle, 0.0f, 80.0f) * PxPi / 180.0f;
	for (PxU32 i = 0; i < PxVehicleLimits::eMAX_NB_WHEELS; i++)
	{
		base.brakeResponseParams[0].wheelResponseMultipliers[i] = 0.0f;
		base.brakeResponseParams[1].wheelResponseMultipliers[i] = 0.0f;
		base.steerResponseParams.wheelResponseMultipliers[i] = 0.0f;
	}
	for (PxU32 i = 0; i < wheelCount; i++)
	{
		const WheelInfo& wheel = wheels[i];
		base.brakeResponseParams[0].wheelResponseMultipliers[i] = 1.0f;
		base.brakeResponseParams[1].wheelResponseMultipliers[i] = wheel.Settings->Handbrake ? 1.0f : 0.0f;
		base.steerResponseParams.wheelResponseMultipliers[i] = wheel.Settings->Steer ? 1.0f : 0.0f;

		const float sprung = std::max(sprungMasses[i], 1.0f);
		PxVehicleSuspensionForceParams& force = base.suspensionForceParams[i];
		force.sprungMass = sprung;
		force.stiffness = sprung * omega * omega;
		force.damping = 2.0f * std::clamp(m_settings.SuspensionDamping, 0.0f, 2.0f) * std::sqrt(force.stiffness * sprung);

		// The wheel sits where it was modelled when the spring carries the vehicle at rest
		PxVehicleSuspensionParams& suspension = base.suspensionParams[i];
		suspension.suspensionAttachment = PxTransform(ToPx(wheel.Center - cmass) + PxVec3(0.0f, travel - restJounce, 0.0f));
		suspension.suspensionTravelDir = PxVec3(0.0f, -1.0f, 0.0f);
		suspension.suspensionTravelDist = travel;
		suspension.wheelAttachment = PxTransform(PxIdentity);

		PxVehicleSuspensionComplianceParams& compliance = base.suspensionComplianceParams[i];
		compliance.wheelToeAngle.clear();
		compliance.wheelCamberAngle.clear();
		compliance.suspForceAppPoint.clear();
		compliance.tireForceAppPoint.clear();
		compliance.wheelToeAngle.addPair(0.0f, 0.0f);
		compliance.wheelCamberAngle.addPair(0.0f, 0.0f);
		compliance.suspForceAppPoint.addPair(0.0f, PxVec3(0.0f, 0.0f, 0.0f));
		compliance.tireForceAppPoint.addPair(0.0f, PxVec3(0.0f, 0.0f, 0.0f));

		const float restLoad = sprung * Gravity;
		PxVehicleTireForceParams& tire = base.tireForceParams[i];
		tire.latStiffX = 0.01f;
		tire.latStiffY = restLoad * 25.0f;
		tire.longStiff = restLoad * 5.0f;
		tire.camberStiff = 0.0f;
		tire.restLoad = restLoad;
		tire.frictionVsSlip[0][0] = 0.0f; tire.frictionVsSlip[0][1] = 1.0f;
		tire.frictionVsSlip[1][0] = 0.1f; tire.frictionVsSlip[1][1] = 1.0f;
		tire.frictionVsSlip[2][0] = 1.0f; tire.frictionVsSlip[2][1] = 1.0f;
		tire.loadFilter[0][0] = 0.0f; tire.loadFilter[0][1] = 0.2308f;
		tire.loadFilter[1][0] = 3.0f; tire.loadFilter[1][1] = 3.0f;

		PxVehicleWheelParams& wheelParams = base.wheelParams[i];
		wheelParams.radius = wheel.Radius;
		wheelParams.halfWidth = wheel.HalfWidth;
		wheelParams.mass = wheelMass;
		wheelParams.moi = 0.5f * wheelMass * wheel.Radius * wheel.Radius;
		wheelParams.dampingRate = 0.25f;
	}

	// Ackermann on the front axle when it is the only one that steers and has two wheels
	base.ackermannParams[0].wheelIds[0] = 0;
	base.ackermannParams[0].wheelIds[1] = wheelCount > 1 ? 1 : 0;
	base.ackermannParams[0].wheelBase = 1.0f;
	base.ackermannParams[0].trackWidth = 1.0f;
	base.ackermannParams[0].strength = 0.0f;
	if (axles.size() > 1 && axles[0].size() == 2 && wheels[axles[0][0]].Settings->Steer && wheels[axles[0][1]].Settings->Steer)
	{
		bool othersSteer = false;
		for (size_t a = 1; a < axles.size(); a++)
		{
			for (PxU32 id : axles[a]) othersSteer |= wheels[id].Settings->Steer;
		}
		if (!othersSteer)
		{
			// wheelIds[0] is the wheel on the negative lateral side
			base.ackermannParams[0].wheelIds[0] = axles[0][1];
			base.ackermannParams[0].wheelIds[1] = axles[0][0];
			base.ackermannParams[0].wheelBase = std::max(wheels[axles[0][0]].Center.z - wheels[axles.back()[0]].Center.z, 0.1f);
			base.ackermannParams[0].trackWidth = std::max(wheels[axles[0][0]].Center.x - wheels[axles[0][1]].Center.x, 0.1f);
			base.ackermannParams[0].strength = 1.0f;
		}
	}

	// Anti-roll bars between the outer wheels of each axle
	vehicle.AntiRollCount = 0;
	vehicle.AntiRollTorque.setToDefault();
	if (m_settings.AntiRoll > 0.0f)
	{
		for (const auto& axle : axles)
		{
			if (axle.size() >= 2 && vehicle.AntiRollCount < PxVehicleLimits::eMAX_NB_AXLES)
			{
				PxVehicleAntiRollForceParams& bar = vehicle.AntiRoll[vehicle.AntiRollCount++];
				bar.wheel0 = axle.front();
				bar.wheel1 = axle.back();
				bar.stiffness = m_settings.AntiRoll * base.suspensionForceParams[axle.front()].stiffness;
			}
		}
	}

	// Engine and drivetrain (the sample's values; torque scales with the mass)
	EngineDrivetrainParams& drive = vehicle.mEngineDriveParams;
	drive.engineParams.torqueCurve.clear();
	drive.engineParams.torqueCurve.addPair(0.0f, 1.0f);
	drive.engineParams.torqueCurve.addPair(0.33f, 1.0f);
	drive.engineParams.torqueCurve.addPair(1.0f, 1.0f);
	drive.engineParams.moi = 1.0f;
	drive.engineParams.peakTorque = m_settings.PeakTorque > 0.0f ? m_settings.PeakTorque : mass * 0.3f;
	drive.engineParams.idleOmega = 0.0f;
	drive.engineParams.maxOmega = std::max(m_settings.MaxRPM, 500.0f) * 2.0f * PxPi / 60.0f;
	drive.engineParams.dampingRateFullThrottle = 0.15f;
	drive.engineParams.dampingRateZeroThrottleClutchEngaged = 2.0f;
	drive.engineParams.dampingRateZeroThrottleClutchDisengaged = 0.35f;

	// Close ratios: an upshift at 0.8 of max rpm lands at ~0.55-0.6, well above the 0.35 downshift point (the sample's
	// 4 / 2 / 1.5 / 1.1 / 1 with up 0.65 and down 0.5 halved the revs on the first shift and hunted between gears)
	const float ratios[] = { -3.5f, 0.0f, 3.5f, 2.4f, 1.75f, 1.3f, 1.0f };
	drive.gearBoxParams.neutralGear = 1;
	drive.gearBoxParams.nbRatios = 7;
	for (PxU32 i = 0; i < 7; i++)
	{
		drive.gearBoxParams.ratios[i] = ratios[i];
	}
	drive.gearBoxParams.finalRatio = std::max(m_settings.FinalDriveRatio, 0.1f);
	drive.gearBoxParams.switchTime = 0.3f; // the sample's 0.5 s in neutral per shift felt sluggish
	for (PxU32 i = 0; i < PxVehicleGearboxParams::eMAX_NB_GEARS; i++)
	{
		drive.autoboxParams.upRatios[i] = 0.8f;
		drive.autoboxParams.downRatios[i] = 0.35f;
	}
	drive.autoboxParams.latency = 1.0f;
	drive.clutchCommandResponseParams.maxResponse = 10.0f;
	drive.clutchParams.accuracyMode = PxVehicleClutchAccuracyMode::eBEST_POSSIBLE;
	drive.clutchParams.estimateIterations = 5;

	PxU32 driven = 0;
	for (PxU32 i = 0; i < wheelCount; i++)
	{
		driven += wheels[i].Settings->Drive ? 1 : 0;
	}
	drive.multiWheelDifferentialParams.setToDefault();
	for (PxU32 i = 0; i < PxVehicleLimits::eMAX_NB_WHEELS; i++)
	{
		const bool drives = i < wheelCount && wheels[i].Settings->Drive;
		// No driven wheel at all: every wheel is connected but the engine never gets throttle (SetInput refuses)
		const float share = driven > 0 ? (drives ? 1.0f / driven : 0.0f) : (i < wheelCount ? 1.0f / wheelCount : 0.0f);
		drive.multiWheelDifferentialParams.torqueRatios[i] = share;
		drive.multiWheelDifferentialParams.aveWheelSpeedRatios[i] = share;
	}
	// The other differentials aren't used, they only have to pass the sample's validity check
	drive.fourWheelDifferentialParams.setToDefault();
	drive.tankDifferentialParams.setToDefault();
	for (PxU32 i = 0; i < PxVehicleLimits::eMAX_NB_WHEELS; i++)
	{
		drive.fourWheelDifferentialParams.torqueRatios[i] = drive.multiWheelDifferentialParams.torqueRatios[i];
		drive.fourWheelDifferentialParams.aveWheelSpeedRatios[i] = drive.multiWheelDifferentialParams.aveWheelSpeedRatios[i];
		drive.tankDifferentialParams.torqueRatios[i] = drive.multiWheelDifferentialParams.torqueRatios[i];
		drive.tankDifferentialParams.aveWheelSpeedRatios[i] = drive.multiWheelDifferentialParams.aveWheelSpeedRatios[i];
	}
	drive.fourWheelDifferentialParams.frontWheelIds[0] = 0;
	drive.fourWheelDifferentialParams.frontWheelIds[1] = wheelCount > 1 ? 1 : 0;
	drive.fourWheelDifferentialParams.rearWheelIds[0] = 0;
	drive.fourWheelDifferentialParams.rearWheelIds[1] = wheelCount > 1 ? 1 : 0;

	// PhysX integration: wheel ray casts, friction, suspension limit constraints
	PhysXIntegrationParams& physxParams = vehicle.mPhysXParams;
	physxParams.physxRoadGeometryQueryParams.roadGeometryQueryType = PxVehiclePhysXRoadGeometryQueryType::eRAYCAST;
	physxParams.physxRoadGeometryQueryParams.defaultFilterData = PxQueryFilterData(PxFilterData(), PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::ePREFILTER);
	physxParams.physxRoadGeometryQueryParams.filterCallback = m_roadFilter.get();
	physxParams.physxRoadGeometryQueryParams.filterDataEntries = nullptr;
	for (PxU32 i = 0; i < PxVehicleLimits::eMAX_NB_WHEELS; i++)
	{
		physxParams.physxMaterialFrictionParams[i].defaultFriction = std::max(m_settings.TireGrip, 0.0f);
		physxParams.physxMaterialFrictionParams[i].materialFrictions = nullptr;
		physxParams.physxMaterialFrictionParams[i].nbMaterialFrictions = 0;
		physxParams.physxSuspensionLimitConstraintParams[i].restitution = 0.0f;
		physxParams.physxSuspensionLimitConstraintParams[i].directionForSuspensionLimitConstraint = PxVehiclePhysXSuspensionLimitConstraintParams::eROAD_GEOMETRY_NORMAL;
		physxParams.physxWheelShapeLocalPoses[i] = PxTransform(PxIdentity);
	}
	physxParams.physxActorCMassLocalPose = PxTransform(ToPx(cmass));
	physxParams.physxActorBoxShapeHalfExtents = ToPx(size * 0.5f);
	physxParams.physxActorBoxShapeLocalPose = PxTransform(ToPx((bodyMin + bodyMax) * 0.5f));

	// The sample's initialize, with our own actor: the body shapes collide, the wheels are only ray casts
	vehicle.mDifferentialType = EngineDriveVehicle::eDIFFTYPE_MULTIWHEELDRIVE;
	vehicle.mTransmissionCommandState.setToDefault();
	vehicle.mTankDriveTransmissionCommandState.setToDefault();
	vehicle.mCommandState.setToDefault();
	if (!vehicle.BaseVehicle::initialize() || !physxParams.isValid(base.axleDescription) || !drive.isValid(base.axleDescription))
	{
		Logger::Error("Vehicle {}: the vehicle parameters are invalid (check the PhysX log above)", m_owner->GetName());
		for (PxShape* shape : shapes) shape->release();
		m_vehicle.reset();
		return false;
	}

	PxRigidDynamic* body = physics.createRigidDynamic(PhysXManager::MatrixToPxTransform(frame));
	for (PxShape* shape : shapes)
	{
		body->attachShape(*shape);
		shape->release(); // the actor holds it
	}
	vehicle.mPhysXState.setToDefault();
	vehicle.mPhysXState.physxActor.rigidBody = body;
	const PxVehiclePhysXRigidActorParams actorParams(base.rigidBodyParams, nullptr);
	PxVehiclePhysXActorConfigure(actorParams, physxParams.physxActorCMassLocalPose, *body);
	body->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_CCD, true);
	body->userData = m_owner;
	PxVehicleConstraintsCreate(base.axleDescription, physics, *body, vehicle.mPhysXState.physxConstraints);
	physXManager->GetScene()->addActor(*body);
	m_roadFilter->Self = body;

	vehicle.mEngineDriveState.setToDefault();
	vehicle.mEngineDriveState.gearboxState.currentGear = drive.gearBoxParams.neutralGear + 1;
	vehicle.mEngineDriveState.gearboxState.targetGear = drive.gearBoxParams.neutralGear + 1;
	vehicle.mTransmissionCommandState.targetGear = PxVehicleEngineDriveTransmissionCommandState::eAUTOMATIC_GEAR;
	vehicle.initComponentSequence(true);

	vehicle.Context.setToDefault();
	vehicle.Context.frame = base.frame;
	vehicle.Context.scale = base.scale;
	vehicle.Context.gravity = PxVec3(0.0f, -Gravity, 0.0f);
	vehicle.Context.physxScene = physXManager->GetScene();
	vehicle.Context.physxActorUpdateMode = PxVehiclePhysXActorUpdateMode::eAPPLY_ACCELERATION;
	// Sticky tires (the low speed regime) are damping constraints, deceleration = damping * speed per tire. With the
	// defaults (0.2 m/s threshold, damping 1) a braked vehicle crept down a 12 degree slope at 0.2-0.4 m/s forever,
	// where the damping balanced gravity. Held below 0.5 m/s after a quarter second, damped hard enough to stand still
	for (PxU32 direction = 0; direction < PxVehicleTireDirectionModes::eMAX_NB_PLANAR_DIRECTIONS; direction++)
	{
		vehicle.Context.tireStickyParams.stickyParams[direction].thresholdSpeed = 0.5f;
		vehicle.Context.tireStickyParams.stickyParams[direction].thresholdTime = 0.25f;
	}
	vehicle.Context.tireStickyParams.stickyParams[PxVehicleTireDirectionModes::eLONGITUDINAL].damping = 60.0f;
	vehicle.Context.tireStickyParams.stickyParams[PxVehicleTireDirectionModes::eLATERAL].damping = 30.0f;

	m_wheelObjects.clear();
	m_wheelRest.clear();
	for (const WheelInfo& wheel : wheels)
	{
		m_wheelObjects.push_back(wheel.Object);
		m_wheelRest.push_back(wheel.Rest);
	}
	Logger::Info("Vehicle {}: {} wheels, {} body shapes, {:.0f} kg", m_owner->GetName(), wheels.size(), shapes.size(), mass);
	physXManager->RegisterVehicle(this);
	return true;
}

void VehicleComponent::DestroyVehicle()
{
	if (!m_vehicle)
	{
		return;
	}
	PhysXManager::GetInstance()->UnregisterVehicle(this);
	PxVehicleConstraintsDestroy(m_vehicle->mPhysXState.physxConstraints);
	if (PxRigidActor* body = m_vehicle->mPhysXState.physxActor.rigidBody)
	{
		body->release();
	}
	m_vehicle->mPhysXState.physxActor.rigidBody = nullptr;
	m_vehicle.reset();
	m_roadFilter->Self = nullptr;
}

void VehicleComponent::Start()
{
	m_initialWorld = m_owner->GetWorldMatrix();
	m_arcade = true;
	m_accelerate = 0.0f;
	m_steerInput = 0.0f;
	m_handbrake = 1.0f;
	m_throttle = 0.0f;
	m_brake = 0.0f;
	m_gear = 1000;
	m_started = true;

	m_wheelInitialLocal.clear();
	CreateVehicle();
	for (GameObject* wheel : m_wheelObjects)
	{
		m_wheelInitialLocal.push_back(wheel->GetLocalMatrix());
	}
	if (m_vehicle && !m_owner->IsActive())
	{
		OnActiveChanged(false);
	}
}

void VehicleComponent::Reset()
{
	if (!m_started)
	{
		return;
	}
	m_started = false;
	DestroyVehicle();
	m_owner->SetWorldMatrix(m_initialWorld);
	for (size_t i = 0; i < m_wheelObjects.size() && i < m_wheelInitialLocal.size(); i++)
	{
		m_wheelObjects[i]->SetLocalMatrix(m_wheelInitialLocal[i]);
	}
	m_wheelObjects.clear();
	m_wheelRest.clear();
	m_wheelInitialLocal.clear();
	m_handbrake = 1.0f;
	m_accelerate = 0.0f;
	m_steerInput = 0.0f;
}

void VehicleComponent::OnActiveChanged(bool active)
{
	if (m_vehicle)
	{
		PhysXManager::SetActorInScene(m_vehicle->mPhysXState.physxActor.rigidBody, active);
	}
}

void VehicleComponent::ApplyArcadeInput()
{
	SpectralVehicle& vehicle = *m_vehicle;
	const PxU32 neutral = vehicle.mEngineDriveParams.gearBoxParams.neutralGear;
	const PxU32 currentGear = vehicle.mEngineDriveState.gearboxState.currentGear;
	const bool shifting = currentGear != vehicle.mEngineDriveState.gearboxState.targetGear;
	const PxU32 automatic = PxVehicleEngineDriveTransmissionCommandState::eAUTOMATIC_GEAR;
	float throttle = 0.0f, brake = 0.0f;
	PxU32 targetGear = vehicle.mTransmissionCommandState.targetGear;
	float steer = 0.0f, handbrake = 0.0f;

	if (m_arcade)
	{
		const float speed = GetSpeed();
		const float accelerate = std::clamp(m_accelerate, -1.0f, 1.0f);
		if (accelerate > 0.01f)
		{
			if (speed < -1.0f)
			{
				brake = accelerate; // still rolling backwards: stop first
			}
			else
			{
				throttle = accelerate;
				// The autobox never shifts up out of reverse, first gear is put in by hand. During every shift PhysX
				// reports neutral as the current gear: that is no reason to command first gear (it also reset the
				// autobox's latency, and the gears flipped up and down)
				targetGear = shifting ? vehicle.mTransmissionCommandState.targetGear : (currentGear <= neutral ? neutral + 1 : automatic);
			}
		}
		else if (accelerate < -0.01f)
		{
			if (speed > 1.0f)
			{
				brake = -accelerate;
			}
			else
			{
				throttle = -accelerate;
				targetGear = shifting ? vehicle.mTransmissionCommandState.targetGear : neutral - 1;
			}
		}
		else
		{
			if (targetGear != automatic && currentGear > neutral && !shifting)
			{
				targetGear = automatic;
			}
			// Nearly stopped without input: hold it on all four wheels, a slope doesn't roll it away
			if (std::fabs(speed) < 1.0f)
			{
				brake = 1.0f;
			}
		}
		steer = m_steerInput;
		handbrake = m_handbrake;
	}
	else
	{
		throttle = m_throttle;
		brake = m_brake;
		steer = m_steerInput;
		handbrake = m_handbrake;
		if (m_gear > 100) targetGear = currentGear <= neutral && throttle > 0.0f ? neutral + 1 : automatic;
		else if (m_gear < 0) targetGear = neutral - 1;
		else targetGear = std::min<PxU32>(neutral + static_cast<PxU32>(m_gear), vehicle.mEngineDriveParams.gearBoxParams.nbRatios - 1);
	}

	// Held by a grabber (a cart pulled along): it rolls freely, no parking brake, holding brake or engine braking, and the
	// tires' low speed stickiness lengthwise is off (it damps 60/s and kept a parked vehicle from starting to roll)
	const auto grabbable = m_owner->GetComponentOfType<GrabbableComponent>();
	const bool held = grabbable && grabbable->IsHeld();
	if (held && throttle <= 0.0f)
	{
		brake = 0.0f;
		handbrake = 0.0f;
		targetGear = neutral;
	}
	vehicle.Context.tireStickyParams.stickyParams[PxVehicleTireDirectionModes::eLONGITUDINAL].thresholdSpeed = held ? 0.0f : 0.5f;

	vehicle.mCommandState.throttle = std::clamp(throttle, 0.0f, 1.0f);
	vehicle.mCommandState.brakes[0] = std::clamp(brake, 0.0f, 1.0f);
	vehicle.mCommandState.brakes[1] = std::clamp(handbrake, 0.0f, 1.0f);
	vehicle.mCommandState.nbBrakes = 2;
	// A positive PhysX steer angle turns the front towards +x, which is right in this left-handed engine (Matrix::GetLeft
	// is -x). Negating it here once made "right" turn left
	vehicle.mCommandState.steer = std::clamp(steer, -1.0f, 1.0f);
	vehicle.mTransmissionCommandState.targetGear = targetGear;
}

void VehicleComponent::StepVehicle(float deltaTime)
{
	if (!m_vehicle || !m_owner->IsActive())
	{
		return;
	}
	ApplyArcadeInput();
	if (PxRigidDynamic* body = GetActor())
	{
		m_vehicle->PreviousPose = body->getGlobalPose();
		for (PxU32 i = 0; i < PxVehicleLimits::eMAX_NB_WHEELS; i++)
		{
			m_vehicle->PreviousWheels[i] = m_vehicle->mBaseState.wheelLocalPoses[i].localPose;
		}
		m_vehicle->HasPrevious = true;
	}
	// More substeps at low speed, where the tire model is stiffest (the sample's advice)
	const float speed = std::fabs(GetSpeed());
	m_vehicle->mComponentSequence.setSubsteps(m_vehicle->mComponentSequenceSubstepGroupHandle, speed < 5.0f ? 3 : 1);
	m_vehicle->step(deltaTime, m_vehicle->Context);
}

namespace
{
	PxTransform Interpolate(const PxTransform& a, const PxTransform& b, float t)
	{
		return PxTransform(a.p + (b.p - a.p) * t, PxSlerp(t, a.q, b.q).getNormalized());
	}
}

void VehicleComponent::WriteTransforms(float alpha)
{
	PxRigidDynamic* body = GetActor();
	if (body == nullptr)
	{
		return;
	}
	const bool blend = m_vehicle->HasPrevious && alpha < 1.0f;
	const Math::Vector3 scale = m_initialWorld.GetScale();
	const PxTransform pose = blend ? Interpolate(m_vehicle->PreviousPose, body->getGlobalPose(), alpha) : body->getGlobalPose();
	const Math::Matrix actor = ToMatrix(pose);
	m_owner->SetWorldMatrix(Math::Matrix::MakeScale(scale) * actor);
	const PxTransform cmassLocal = body->getCMassLocalPose();
	for (size_t i = 0; i < m_wheelObjects.size(); i++)
	{
		const PxTransform& current = m_vehicle->mBaseState.wheelLocalPoses[i].localPose;
		const PxTransform wheel = blend ? Interpolate(m_vehicle->PreviousWheels[i], current, alpha) : current;
		m_wheelObjects[i]->SetWorldMatrix(m_wheelRest[i] * ToMatrix(cmassLocal * wheel) * actor);
	}
}

void VehicleComponent::WriteInterpolatedTransforms(float alpha)
{
	if (m_vehicle && m_owner->IsActive())
	{
		WriteTransforms(alpha);
	}
}

void VehicleComponent::Update(float deltaTime)
{
	// The transforms are written after the physics steps (WriteInterpolatedTransforms)
}

void VehicleComponent::SetInput(float accelerate, float steer, float handbrake)
{
	m_arcade = true;
	m_accelerate = accelerate;
	m_steerInput = steer;
	m_handbrake = handbrake;
}

void VehicleComponent::SetThrottle(float throttle) { m_arcade = false; m_throttle = throttle; }
void VehicleComponent::SetBrake(float brake) { m_arcade = false; m_brake = brake; }
void VehicleComponent::SetSteer(float steer) { m_steerInput = steer; }
void VehicleComponent::SetHandbrake(float handbrake) { m_handbrake = handbrake; }
void VehicleComponent::SetGear(int gear) { m_arcade = false; m_gear = gear; }

PxRigidDynamic* VehicleComponent::GetActor() const
{
	return m_vehicle && m_vehicle->mPhysXState.physxActor.rigidBody ? m_vehicle->mPhysXState.physxActor.rigidBody->is<PxRigidDynamic>() : nullptr;
}

float VehicleComponent::GetSpeed() const
{
	PxRigidDynamic* body = GetActor();
	if (body == nullptr)
	{
		return 0.0f;
	}
	return body->getLinearVelocity().dot(body->getGlobalPose().q.getBasisVector2());
}

Math::Vector3 VehicleComponent::GetVelocity() const
{
	PxRigidDynamic* body = GetActor();
	return body ? PhysXManager::PxVector3ToVector3(body->getLinearVelocity()) : Math::Vector3(0.0f, 0.0f, 0.0f);
}

Math::Vector3 VehicleComponent::GetInertia() const
{
	if (!m_vehicle)
	{
		return Math::Vector3(0.0f, 0.0f, 0.0f);
	}
	const PxVec3& moi = m_vehicle->mBaseParams.rigidBodyParams.moi;
	return Math::Vector3(moi.x, moi.y, moi.z);
}

Math::Vector3 VehicleComponent::ComputeAutoInertia() const
{
	// The same body box CreateVehicle uses: the Vehicle meshes, or a box over the wheels without any
	const Math::Matrix frameInverse = GetVehicleFrame().GetInverse();
	std::vector<GameObject*> wheelObjects;
	for (const Wheel& wheel : m_wheels)
	{
		if (GameObject* object = FindObject(wheel.Object)) wheelObjects.push_back(object);
	}
	Math::Vector3 low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
	std::vector<GameObject*> stack{ m_owner };
	while (!stack.empty())
	{
		GameObject* object = stack.back();
		stack.pop_back();
		if (std::find(wheelObjects.begin(), wheelObjects.end(), object) != wheelObjects.end())
		{
			continue;
		}
		auto mesh = object->GetComponentOfType<MeshComponent>();
		if (mesh && mesh->GetMesh() && mesh->GetPhysicsType() == PhysXManager::PhysicsType::VehicleActor)
		{
			TransformedBounds(*mesh->GetMesh(), object->GetWorldMatrix() * frameInverse, low, high);
		}
		for (GameObject* child : object->GetChildren())
		{
			stack.push_back(child);
		}
	}
	const float mass = std::max(m_settings.Mass, 10.0f);
	if (low.x > high.x)
	{
		// No body meshes: the box over the wheels
		Math::Vector3 wheelLow(FLT_MAX, FLT_MAX, FLT_MAX), wheelHigh(-FLT_MAX, -FLT_MAX, -FLT_MAX);
		for (GameObject* wheel : wheelObjects)
		{
			const Math::Vector3 p = (wheel->GetWorldMatrix() * frameInverse).GetPosition();
			wheelLow = Math::Vector3(std::min(wheelLow.x, p.x), std::min(wheelLow.y, p.y), std::min(wheelLow.z, p.z));
			wheelHigh = Math::Vector3(std::max(wheelHigh.x, p.x), std::max(wheelHigh.y, p.y), std::max(wheelHigh.z, p.z));
		}
		if (wheelObjects.empty())
		{
			return BoxInertia(mass, Math::Vector3(1.8f, 1.5f, 4.5f));
		}
		return BoxInertia(mass, Math::Vector3(std::max(wheelHigh.x - wheelLow.x, 0.8f), 0.7f, std::max(wheelHigh.z - wheelLow.z + 0.7f, 1.2f)));
	}
	return BoxInertia(mass, Math::Vector3(std::max(high.x - low.x, 0.5f), std::max(high.y - low.y, 0.5f), std::max(high.z - low.z, 0.5f)));
}

float VehicleComponent::GetRPM() const
{
	return m_vehicle ? m_vehicle->mEngineDriveState.engineState.rotationSpeed * 60.0f / (2.0f * PxPi) : 0.0f;
}

int VehicleComponent::GetGear() const
{
	if (!m_vehicle)
	{
		return 0;
	}
	// PhysX is in neutral during a shift, the gear it shifts into is the one to show
	return static_cast<int>(m_vehicle->mEngineDriveState.gearboxState.targetGear) - static_cast<int>(m_vehicle->mEngineDriveParams.gearBoxParams.neutralGear);
}

bool VehicleComponent::IsWheelOnGround(int wheel) const
{
	if (!m_vehicle || wheel < 0 || wheel >= GetWheelCount())
	{
		return false;
	}
	return m_vehicle->mBaseState.roadGeomStates[wheel].hitState && PxVehicleIsWheelOnGround(m_vehicle->mBaseState.suspensionStates[wheel]);
}

bool VehicleComponent::IsOnGround() const
{
	for (int i = 0; i < GetWheelCount(); i++)
	{
		if (IsWheelOnGround(i)) return true;
	}
	return false;
}

void VehicleComponent::Teleport(const Math::Matrix& transform)
{
	PxRigidDynamic* body = GetActor();
	if (body == nullptr)
	{
		return;
	}
	Math::Matrix frame = transform;
	frame.OrthoNormalize();
	body->setGlobalPose(PhysXManager::MatrixToPxTransform(frame));
	body->setLinearVelocity(PxVec3(0.0f));
	body->setAngularVelocity(PxVec3(0.0f));
	for (PxU32 i = 0; i < PxVehicleLimits::eMAX_NB_WHEELS; i++)
	{
		m_vehicle->mBaseState.wheelRigidBody1dStates[i].setToDefault();
		m_vehicle->mBaseState.suspensionStates[i].setToDefault();
	}
	// Nothing to blend from across a teleport
	m_vehicle->HasPrevious = false;
	WriteTransforms(1.0f);
}

void VehicleComponent::AddImpulse(const Math::Vector3& impulse, const Math::Vector3& position)
{
	if (PxRigidDynamic* body = GetActor())
	{
		PxRigidBodyExt::addForceAtPos(*body, ToPx(impulse), ToPx(position), PxForceMode::eIMPULSE);
	}
}

Json::Object VehicleComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Mass", m_settings.Mass);
	object.emplace("CenterOfMassOffset", Json::Array{ m_settings.CenterOfMassOffset.x, m_settings.CenterOfMassOffset.y, m_settings.CenterOfMassOffset.z });
	object.emplace("PeakTorque", m_settings.PeakTorque);
	object.emplace("MaxRPM", m_settings.MaxRPM);
	object.emplace("FinalDriveRatio", m_settings.FinalDriveRatio);
	object.emplace("MaxSteerAngle", m_settings.MaxSteerAngle);
	object.emplace("SuspensionTravel", m_settings.SuspensionTravel);
	object.emplace("SuspensionFrequency", m_settings.SuspensionFrequency);
	object.emplace("SuspensionDamping", m_settings.SuspensionDamping);
	object.emplace("TireGrip", m_settings.TireGrip);
	object.emplace("BrakeTorque", m_settings.BrakeTorque);
	object.emplace("WheelRadius", m_settings.WheelRadius);
	object.emplace("WheelWidth", m_settings.WheelWidth);
	object.emplace("AntiRoll", m_settings.AntiRoll);
	object.emplace("MomentOfInertia", Json::Array{ m_settings.MomentOfInertia.x, m_settings.MomentOfInertia.y, m_settings.MomentOfInertia.z });
	Json::Array wheels;
	for (const Wheel& wheel : m_wheels)
	{
		Json::Object entry;
		entry.emplace("Object", wheel.Object);
		entry.emplace("Steer", wheel.Steer);
		entry.emplace("Drive", wheel.Drive);
		entry.emplace("Handbrake", wheel.Handbrake);
		wheels.push_back(entry);
	}
	object.emplace("Wheels", wheels);
	return object;
}

void VehicleComponent::LoadComponent(const rapidjson::Value& object)
{
	auto number = [&](const char* name, float& value)
	{
		if (object.HasMember(name) && object[name].IsNumber())
		{
			value = object[name].GetFloat();
		}
	};
	number("Mass", m_settings.Mass);
	number("PeakTorque", m_settings.PeakTorque);
	number("MaxRPM", m_settings.MaxRPM);
	number("FinalDriveRatio", m_settings.FinalDriveRatio);
	number("MaxSteerAngle", m_settings.MaxSteerAngle);
	number("SuspensionTravel", m_settings.SuspensionTravel);
	number("SuspensionFrequency", m_settings.SuspensionFrequency);
	number("SuspensionDamping", m_settings.SuspensionDamping);
	number("TireGrip", m_settings.TireGrip);
	number("BrakeTorque", m_settings.BrakeTorque);
	number("WheelRadius", m_settings.WheelRadius);
	number("WheelWidth", m_settings.WheelWidth);
	number("AntiRoll", m_settings.AntiRoll);
	if (object.HasMember("CenterOfMassOffset") && object["CenterOfMassOffset"].IsArray() && object["CenterOfMassOffset"].Size() == 3)
	{
		const auto& offset = object["CenterOfMassOffset"];
		if (offset[0].IsNumber() && offset[1].IsNumber() && offset[2].IsNumber())
		{
			m_settings.CenterOfMassOffset = Math::Vector3(offset[0].GetFloat(), offset[1].GetFloat(), offset[2].GetFloat());
		}
	}
	if (object.HasMember("MomentOfInertia") && object["MomentOfInertia"].IsArray() && object["MomentOfInertia"].Size() == 3)
	{
		const auto& inertia = object["MomentOfInertia"];
		if (inertia[0].IsNumber() && inertia[1].IsNumber() && inertia[2].IsNumber())
		{
			m_settings.MomentOfInertia = Math::Vector3(inertia[0].GetFloat(), inertia[1].GetFloat(), inertia[2].GetFloat());
		}
	}
	m_wheels.clear();
	if (object.HasMember("Wheels") && object["Wheels"].IsArray())
	{
		for (const auto& entry : object["Wheels"].GetArray())
		{
			if (!entry.IsObject() || !entry.HasMember("Object") || !entry["Object"].IsString())
			{
				continue;
			}
			Wheel wheel;
			wheel.Object = entry["Object"].GetString();
			if (entry.HasMember("Steer") && entry["Steer"].IsBool()) wheel.Steer = entry["Steer"].GetBool();
			if (entry.HasMember("Drive") && entry["Drive"].IsBool()) wheel.Drive = entry["Drive"].GetBool();
			if (entry.HasMember("Handbrake") && entry["Handbrake"].IsBool()) wheel.Handbrake = entry["Handbrake"].GetBool();
			m_wheels.push_back(wheel);
		}
	}
}

#ifdef EDITOR
void VehicleComponent::ComponentEditor()
{
	ImGui::PushItemWidth(110.0f);
	ImGui::DragFloat("Mass (kg)", &m_settings.Mass, 10.0f, 10.0f, 200000.0f, "%.0f");
	ImGui::DragFloat3("Center Of Mass Offset", &m_settings.CenterOfMassOffset.x, 0.01f);
	ImGui::SetItemTooltip("Added to the automatic center of mass: the middle of the wheels at wheel center height. Lower is more stable");
	{
		// Pitch / yaw / roll inertia, 0 on an axis = the automatic value shown beside it
		const Math::Vector3 automatic = ComputeAutoInertia();
		Math::Vector3& inertia = m_settings.MomentOfInertia;
		const char* axes[3] = { "Pitch", "Yaw", "Roll" };
		float* values[3] = { &inertia.x, &inertia.y, &inertia.z };
		const float autoValues[3] = { automatic.x, automatic.y, automatic.z };
		ImGui::Text("Moment Of Inertia (kg m2)");
		ImGui::SetItemTooltip("Around the center of mass. Higher = the body pitches and rolls slower over bumps and in turns. "
			"Auto = a solid box the size of the body; real cars are lower in roll (mass sits low and in the middle)");
		for (int axis = 0; axis < 3; axis++)
		{
			char autoFormat[32];
			snprintf(autoFormat, sizeof(autoFormat), "Auto (%.0f)", autoValues[axis]);
			ImGui::DragFloat(axes[axis], values[axis], std::max(autoValues[axis], 100.0f) * 0.005f, 0.0f, 1.0e7f, *values[axis] > 0.0f ? "%.0f" : autoFormat);
			ImGui::SetItemTooltip("0 = Auto");
		}
		if (ImGui::SmallButton("Set To Auto Values"))
		{
			inertia = automatic;
		}
		ImGui::SetItemTooltip("Fills in the automatic values to scale from");
		ImGui::SameLine();
		if (ImGui::SmallButton("Clear"))
		{
			inertia = Math::Vector3(0.0f, 0.0f, 0.0f);
		}
	}
	ImGui::Separator();
	ImGui::DragFloat("Engine Torque (Nm)", &m_settings.PeakTorque, 5.0f, 0.0f, 100000.0f, m_settings.PeakTorque > 0.0f ? "%.0f" : "Auto");
	ImGui::SetItemTooltip("0 = 0.3 Nm per kg of the vehicle's mass");
	ImGui::DragFloat("Max RPM", &m_settings.MaxRPM, 50.0f, 500.0f, 20000.0f, "%.0f");
	ImGui::DragFloat("Final Drive Ratio", &m_settings.FinalDriveRatio, 0.05f, 0.1f, 30.0f);
	ImGui::SetItemTooltip("Higher = more pulling power, lower top speed");
	ImGui::DragFloat("Max Steer Angle", &m_settings.MaxSteerAngle, 0.5f, 0.0f, 80.0f, "%.1f deg");
	ImGui::Separator();
	ImGui::DragFloat("Suspension Travel (m)", &m_settings.SuspensionTravel, 0.005f, 0.02f, 2.0f);
	ImGui::DragFloat("Suspension Frequency (Hz)", &m_settings.SuspensionFrequency, 0.02f, 0.2f, 10.0f);
	ImGui::SetItemTooltip("How fast the body bounces on its springs: lower is softer");
	ImGui::DragFloat("Suspension Damping", &m_settings.SuspensionDamping, 0.01f, 0.0f, 2.0f);
	ImGui::SetItemTooltip("1 = settles without bouncing");
	ImGui::DragFloat("Anti-Roll", &m_settings.AntiRoll, 0.01f, 0.0f, 3.0f);
	ImGui::DragFloat("Tire Grip", &m_settings.TireGrip, 0.01f, 0.0f, 5.0f);
	ImGui::DragFloat("Brake Torque (Nm)", &m_settings.BrakeTorque, 10.0f, 0.0f, 200000.0f, m_settings.BrakeTorque > 0.0f ? "%.0f" : "Auto");
	ImGui::DragFloat("Wheel Radius (m)", &m_settings.WheelRadius, 0.005f, 0.0f, 5.0f, m_settings.WheelRadius > 0.0f ? "%.3f" : "From Mesh");
	ImGui::DragFloat("Wheel Width (m)", &m_settings.WheelWidth, 0.005f, 0.0f, 5.0f, m_settings.WheelWidth > 0.0f ? "%.3f" : "From Mesh");
	ImGui::PopItemWidth();

	ImGui::Separator();
	ImGui::Text("Wheels");
	ImGui::SameLine();
	if (ImGui::SmallButton("Find Wheels"))
	{
		AutoSetupWheels();
	}
	ImGui::SetItemTooltip("Lists the objects under the vehicle with \"wheel\" in their names: front ones steer, rear ones get the handbrake");
	int removeIndex = -1;
	for (size_t i = 0; i < m_wheels.size(); i++)
	{
		Wheel& wheel = m_wheels[i];
		ImGui::PushID(static_cast<int>(i));
		char name[128] = {};
		strncpy_s(name, wheel.Object.c_str(), sizeof(name) - 1);
		ImGui::SetNextItemWidth(120.0f);
		if (ImGui::InputText("##object", name, sizeof(name)))
		{
			wheel.Object = name;
		}
		if (FindObject(wheel.Object) == nullptr && ImGui::IsItemVisible())
		{
			ImGui::SetItemTooltip("No object with this name under the vehicle");
		}
		ImGui::SameLine(); ImGui::Checkbox("Steer", &wheel.Steer);
		ImGui::SameLine(); ImGui::Checkbox("Drive", &wheel.Drive);
		ImGui::SameLine(); ImGui::Checkbox("Handbrake", &wheel.Handbrake);
		ImGui::SameLine();
		if (ImGui::SmallButton("X"))
		{
			removeIndex = static_cast<int>(i);
		}
		ImGui::PopID();
	}
	if (removeIndex >= 0)
	{
		m_wheels.erase(m_wheels.begin() + removeIndex);
	}
	if (ImGui::SmallButton("Add Wheel"))
	{
		m_wheels.push_back(Wheel{});
	}
	if (m_wheels.empty())
	{
		ImGui::TextDisabled("Empty: wheels are found by name when the game starts");
	}
	if (m_vehicle)
	{
		ImGui::Separator();
		ImGui::Text("Speed %.1f km/h  Gear %d  RPM %.0f", GetSpeed() * 3.6f, GetGear(), GetRPM());
	}
}

void VehicleComponent::DrawBodyHulls()
{
	// The convex hull of every Vehicle mesh under the vehicle: what it collides with. Hidden collision meshes (Visible
	// off) are otherwise invisible in the editor, and the physics view doesn't draw the prefab editor's world
	std::vector<GameObject*> wheelObjects;
	for (const Wheel& wheel : m_wheels)
	{
		if (GameObject* object = FindObject(wheel.Object)) wheelObjects.push_back(object);
	}
	std::vector<GameObject*> stack{ m_owner };
	while (!stack.empty())
	{
		GameObject* object = stack.back();
		stack.pop_back();
		if (std::find(wheelObjects.begin(), wheelObjects.end(), object) != wheelObjects.end())
		{
			continue;
		}
		for (GameObject* child : object->GetChildren())
		{
			stack.push_back(child);
		}
		auto mesh = object->GetComponentOfType<MeshComponent>();
		if (!mesh || !mesh->GetMesh() || mesh->GetPhysicsType() != PhysXManager::PhysicsType::VehicleActor)
		{
			continue;
		}
		PxConvexMesh* hull = PhysXManager::GetInstance()->GetModelConvexMesh(mesh->GetMesh().get());
		if (hull == nullptr)
		{
			continue;
		}
		// Visible body parts in teal, collision only meshes in a brighter green
		const Math::Vector4 color = mesh->IsVisible() ? Math::Vector4(0.3f, 0.85f, 0.85f, 1.0f) : Math::Vector4(0.35f, 1.0f, 0.45f, 1.0f);
		const Math::Matrix& world = object->GetWorldMatrix();
		const PxVec3* vertices = hull->getVertices();
		const PxU8* indices = hull->getIndexBuffer();
		for (PxU32 p = 0; p < hull->getNbPolygons(); p++)
		{
			PxHullPolygon polygon;
			hull->getPolygonData(p, polygon);
			for (PxU32 k = 0; k < polygon.mNbVerts; k++)
			{
				const PxVec3& a = vertices[indices[polygon.mIndexBase + k]];
				const PxVec3& b = vertices[indices[polygon.mIndexBase + (k + 1) % polygon.mNbVerts]];
				// On top: collision shapes mostly sit inside the visible body
				Render::DrawLineOnTop(Math::Vector3(a.x, a.y, a.z).Transform(world), Math::Vector3(b.x, b.y, b.z).Transform(world), color);
			}
		}
	}
}

void VehicleComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}
	DrawBodyHulls();
	if (m_vehicle)
	{
		return;
	}
	// Wheel circles and the suspension travel above each wheel center
	const Math::Matrix frame = GetVehicleFrame();
	const Math::Vector3 right = frame.GetLeft() * -1.0f;
	const Math::Vector3 up = frame.GetUp();
	const Math::Vector3 front = frame.GetFront();
	const Math::Vector4 color(0.95f, 0.75f, 0.2f, 1.0f);
	for (const Wheel& wheel : m_wheels)
	{
		GameObject* object = FindObject(wheel.Object);
		if (object == nullptr)
		{
			continue;
		}
		float radius = m_settings.WheelRadius;
		if (radius <= 0.0f)
		{
			radius = 0.35f;
			if (auto mesh = object->GetComponentOfType<MeshComponent>(); mesh && mesh->GetMesh())
			{
				Math::Matrix rest = object->GetWorldMatrix() * frame.GetInverse();
				rest.SetPosition(Math::Vector3(0.0f, 0.0f, 0.0f));
				Math::Vector3 low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
				TransformedBounds(*mesh->GetMesh(), rest, low, high);
				radius = std::max(high.y - low.y, high.z - low.z) * 0.5f;
			}
		}
		const Math::Vector3 center = object->GetWorldMatrix().GetPosition();
		Render::DrawWireCircle(center, up, front, radius, color);
		Render::DrawLine(center, center + up * m_settings.SuspensionTravel, color);
		if (wheel.Steer)
		{
			Render::DrawArrow(center + up * (radius + 0.05f), center + up * (radius + 0.05f) + front * 0.4f, color);
		}
	}
	(void)right;
}
#endif
