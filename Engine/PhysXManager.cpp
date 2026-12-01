#include "PhysXManager.h"
#include "GpuProfiler.h"
#include "Mesh.h"
#include "Model.h"
#include <functional>
#include <thread>
#include <set>
#include "Logger.h"
#include "GameObject.h"
#include "ScriptComponent.h"
#include "ObjectManager.h"
#ifdef EDITOR
#include "Editor.h"
#endif
#include "iRender.h"
#include "VehicleComponent.h"
#include "MeshComponent.h"
#include "vehicle/PxVehicleAPI.h"

std::unordered_map<PhysXManager::PhysicsShape, std::string> PhysXManager::PhysicsShapeToString = {
	{PhysicsShape::Box, "Box" },
	{PhysicsShape::Sphere, "Sphere" },
	{PhysicsShape::TriangleMesh, "Triangle Mesh" },
	{PhysicsShape::ConvexMesh, "Convex Mesh" },
};

PxFilterFlags CustomFilterShader(
	PxFilterObjectAttributes attributes0, PxFilterData filterData0,
	PxFilterObjectAttributes attributes1, PxFilterData filterData1,
	PxPairFlags& pairFlags, const void* constantBlock, PxU32 constantBlockSize)
{
	// word2 = ragdoll id, word1 = the body's bit in it, word3 = the bits of the bodies it doesn't collide with:
	// bodies that overlap at their joints must not push each other apart (RagdollComponent::Activate)
	if (filterData0.word2 != 0 && filterData0.word2 == filterData1.word2)
	{
		if (filterData0.word1 == 0 || filterData1.word1 == 0 || (filterData0.word3 & filterData1.word1) != 0 || (filterData1.word3 & filterData0.word1) != 0)
		{
			return PxFilterFlag::eSUPPRESS;
		}
	}
	const bool trigger0 = PxFilterObjectIsTrigger(attributes0);
	const bool trigger1 = PxFilterObjectIsTrigger(attributes1);
	const bool static0 = PxGetFilterObjectType(attributes0) == PxFilterObjectType::eRIGID_STATIC;
	const bool static1 = PxGetFilterObjectType(attributes1) == PxFilterObjectType::eRIGID_STATIC;
	// Simulation word0 FilterStaticOnly: only touches static actors (a branch cut off a tree falls to the ground and
	// fades, nothing moving bumps into it)
	if (((filterData0.word0 & PhysXManager::FilterStaticOnly) && !static1) || ((filterData1.word0 & PhysXManager::FilterStaticOnly) && !static0))
	{
		return PxFilterFlag::eSUPPRESS;
	}
	if (trigger0 || trigger1)
	{
		// Triggers report dynamic and kinematic bodies (character controllers too), not level geometry or each other
		if ((trigger0 && trigger1) || (trigger0 ? static1 : static0))
		{
			return PxFilterFlag::eSUPPRESS;
		}
		pairFlags = PxPairFlag::eTRIGGER_DEFAULT;
		return PxFilterFlag::eDEFAULT;
	}
	// The scene keeps kinematic-kinematic and kinematic-static pairs for the triggers, they never collide
	if ((static0 || PxFilterObjectIsKinematic(attributes0)) && (static1 || PxFilterObjectIsKinematic(attributes1)))
	{
		return PxFilterFlag::eSUPPRESS;
	}
	pairFlags = PxPairFlag::eCONTACT_DEFAULT
		| PxPairFlag::eNOTIFY_TOUCH_FOUND
		| PxPairFlag::eNOTIFY_CONTACT_POINTS
		| PxPairFlag::eDETECT_CCD_CONTACT;

	return PxFilterFlag::eDEFAULT;
}

PhysXManager::PhysXManager()
	: m_lastSimulationTick(0.0f)
	, m_accumulatedTime(0.0f)
	, m_fixedTimeAccumulator(0.0f)
{
	Logger::Info("PhysXManager initialized");

	m_foundation = PxCreateFoundation(PX_PHYSICS_VERSION, m_allocator, m_errorCallback);
	m_physics = PxCreatePhysics(PX_PHYSICS_VERSION, *m_foundation, PxTolerancesScale());

	PxSceneDesc sceneDesc(m_physics->getTolerancesScale());
	sceneDesc.gravity = PxVec3(0.0f, -9.81f, 0.0f);
	// Every core but the main and audio threads' (2 before: a pile of active bodies took 3-4 ms a step)
	const unsigned int cores = std::thread::hardware_concurrency();
	m_dispatcher = PxDefaultCpuDispatcherCreate(cores > 4 ? cores - 2 : 2);
	sceneDesc.cpuDispatcher = m_dispatcher;
	sceneDesc.filterShader = CustomFilterShader;
	sceneDesc.flags |= PxSceneFlag::eENABLE_CCD;
	// TGS: converges joint chains, articulations (ropes) and large mass ratios far better than PGS
	sceneDesc.solverType = PxSolverType::eTGS;
	// Trigger volumes are kinematic, these pairs have to reach the filter shader to be reported
	sceneDesc.kineKineFilteringMode = PxPairFilteringMode::eKEEP;
	sceneDesc.staticKineFilteringMode = PxPairFilteringMode::eKEEP;
	m_scene = m_physics->createScene(sceneDesc);
	//m_scene->setVisualizationParameter(PxVisualizationParameter::eSCALE, 1.0f);
	//m_scene->setVisualizationParameter(PxVisualizationParameter::eCOLLISION_SHAPES, 1.0f);
	m_scene->setSimulationEventCallback(this);
	// PhysX 5 cooks through free functions that take the params (the PxCooking object is gone)
	m_cookingParams = PxCookingParams(m_physics->getTolerancesScale());
	m_cookingParams.meshWeldTolerance = 0.01f;
	m_cookingParams.meshPreprocessParams |= PxMeshPreprocessingFlag::eDISABLE_ACTIVE_EDGES_PRECOMPUTE;

	m_controllerManager = PxCreateControllerManager(*m_scene);
	PxInitVehicleExtension(*m_foundation);

	m_defaultMaterial = m_physics->createMaterial(0.8f, 0.5f, 0.1f);
#ifdef EDITOR
	m_defaultShapeFlag = /*PxShapeFlag::eVISUALIZATION | */PxShapeFlag::eSCENE_QUERY_SHAPE | PxShapeFlag::eSIMULATION_SHAPE;
#else
	m_defaultShapeFlag = PxShapeFlag::eSCENE_QUERY_SHAPE | PxShapeFlag::eSIMULATION_SHAPE;
#endif // EDITOR
}

PhysXManager::~PhysXManager()
{
	// Everything that references the foundation has to be released before it
	ReleaseRuntimeJoints();
	for (auto& [model, convexMesh] : m_convexMeshCache)
	{
		convexMesh->release();
	}
	m_convexMeshCache.clear();
	for (auto& [model, triangleMesh] : m_triangleMeshCache)
	{
		triangleMesh->release();
	}
	m_triangleMeshCache.clear();
	if (m_controllerManager) m_controllerManager->release();
	if (m_scene) m_scene->release();
	if (m_dispatcher) m_dispatcher->release();
	PxCloseVehicleExtension();
	if (m_physics) m_physics->release();
	if (m_foundation) m_foundation->release();
	s_shutDown = true;
}


void PhysXManager::DetachShapesFromActor(PxRigidActor* actor)
{
	PxU32 numShapes = actor->getNbShapes();
	PxShape** shapes = new PxShape*[numShapes];
	actor->getShapes(shapes, numShapes);
	for (PxU32 i = 0; i < numShapes; i++)
	{
		actor->detachShape(*shapes[i]);
	}
	delete[] shapes;
}

void PhysXManager::SetActorInScene(physx::PxActor* actor, bool inScene)
{
	if (actor == nullptr || s_shutDown)
	{
		return;
	}
	PxScene* scene = GetInstance()->GetScene();
	if (!inScene && actor->getScene())
	{
		actor->getScene()->removeActor(*actor);
	}
	else if (inScene && actor->getScene() == nullptr && scene)
	{
		scene->addActor(*actor);
	}
}

physx::PxTransform PhysXManager::MatrixToPxTransform(const Math::Matrix& transform)
{
	auto scaledMatrix = transform;
	auto scale = scaledMatrix.GetScale();
	scale.x = 1.0f / scale.x;
	scale.y = 1.0f / scale.y;
	scale.z = 1.0f / scale.z;
	scaledMatrix = Math::Matrix::MakeScale(scale) * scaledMatrix;
	
	PxMat44 pxMatrix = *static_cast<PxMat44*>((void*)&scaledMatrix);
	return PxTransform(pxMatrix);
}

Math::Vector3 PhysXManager::PxVector3ToVector3(const physx::PxExtendedVec3& vector)
{
	return Math::Vector3(static_cast<float>(vector.x), static_cast<float>(vector.y), static_cast<float>(vector.z));
}

Math::Vector3 PhysXManager::PxVector3ToVector3(const physx::PxVec3& vector)
{
	return Math::Vector3(vector.x, vector.y, vector.z);
}

physx::PxVec3 PhysXManager::Vector3ToPxVector3(const Math::Vector3& vector)
{
	return physx::PxVec3(vector.x, vector.y, vector.z);
}

float PhysXManager::GetLastSimulationTick() const
{
	return m_lastSimulationTick;
}

float PhysXManager::GetTimeSinceLastSimulationTick() const
{
	return m_accumulatedTime - m_lastSimulationTick;
}

PxControllerManager* PhysXManager::GetControllerManager()
{
	return m_controllerManager;
}

void PhysXManager::onContact(const PxContactPairHeader& pairHeader, const PxContactPair* pairs, PxU32 nbPairs)
{
	if (pairHeader.flags & (PxContactPairHeaderFlag::eREMOVED_ACTOR_0 | PxContactPairHeaderFlag::eREMOVED_ACTOR_1))
	{
		return;
	}

	GameObject* object0 = static_cast<GameObject*>(pairHeader.actors[0]->userData);
	GameObject* object1 = static_cast<GameObject*>(pairHeader.actors[1]->userData);
	if (object0 == nullptr && object1 == nullptr)
	{
		return;
	}

	for (PxU32 i = 0; i < nbPairs; i++)
	{
		const PxContactPair& cp = pairs[i];

		if (cp.events & PxPairFlag::eNOTIFY_TOUCH_FOUND)
		{
			PxContactPairPoint contactPoints[8];
			PxU32 numPoints = cp.extractContacts(contactPoints, 8);
			float impulse = 0.0f;
			Math::Vector3 position;
			for (PxU32 p = 0; p < numPoints; p++)
			{
				impulse += contactPoints[p].impulse.magnitude();
				position += PxVector3ToVector3(contactPoints[p].position);
			}
			if (numPoints > 0)
			{
				position /= static_cast<float>(numPoints);
			}
			m_pendingContacts.push_back(ContactEvent{ object0, object1, impulse, position });
		}
	}
}

void PhysXManager::onTrigger(PxTriggerPair* pairs, PxU32 count)
{
	for (PxU32 i = 0; i < count; i++)
	{
		const PxTriggerPair& pair = pairs[i];
		const TriggerShapePair shapes{ pair.triggerShape, pair.otherShape };
		if (pair.status & PxPairFlag::eNOTIFY_TOUCH_LOST)
		{
			// The shapes may be released already (eREMOVED_SHAPE_*), only their addresses are used
			RemoveTriggerShapePair(shapes);
		}
		else if (pair.status & PxPairFlag::eNOTIFY_TOUCH_FOUND)
		{
			if (pair.flags & (PxTriggerPairFlag::eREMOVED_SHAPE_TRIGGER | PxTriggerPairFlag::eREMOVED_SHAPE_OTHER))
			{
				continue;
			}
			GameObject* trigger = static_cast<GameObject*>(pair.triggerActor->userData);
			GameObject* other = static_cast<GameObject*>(pair.otherActor->userData);
			if (trigger == nullptr || other == nullptr || trigger == other)
			{
				continue;
			}
			// A new shape can reuse a released one's address before its lost pair arrives
			RemoveTriggerShapePair(shapes);
			const TriggerObjectPair objects{ trigger, other };
			m_triggerShapePairs[shapes] = objects;
			if (m_triggerOverlaps[objects]++ == 0)
			{
				m_pendingTriggers.push_back(TriggerEvent{ objects, true });
			}
		}
	}
}

void PhysXManager::RemoveTriggerShapePair(const TriggerShapePair& shapes)
{
	auto shapePair = m_triggerShapePairs.find(shapes);
	if (shapePair == m_triggerShapePairs.end())
	{
		return;
	}
	const TriggerObjectPair objects = shapePair->second;
	m_triggerShapePairs.erase(shapePair);
	auto overlap = m_triggerOverlaps.find(objects);
	if (overlap != m_triggerOverlaps.end() && --overlap->second <= 0)
	{
		m_triggerOverlaps.erase(overlap);
		m_pendingTriggers.push_back(TriggerEvent{ objects, false });
	}
}

void PhysXManager::DispatchTriggers()
{
	enum class Phase { Enter, Stay, Leave };
	// Both objects hear about it: the trigger gets the other object, the other object gets the trigger.
	// Destroyed objects are skipped, an inactive one is still passed (it leaves when its actor is released)
	auto notify = [](GameObject* receiver, GameObject* other, Phase phase)
	{
		ObjectManager* objects = ObjectManager::GetInstance();
		if (!objects->IsAlive(receiver) || !receiver->IsActive() || !objects->IsAlive(other))
		{
			return;
		}
		const auto components = receiver->GetComponents();
		for (auto& comp : components)
		{
			if (auto scriptComponent = comp->Is<ScriptComponent>(); scriptComponent && scriptComponent->GetScript())
			{
				Script* script = scriptComponent->GetScript().get();
				switch (phase)
				{
				case Phase::Enter: script->OnTriggerEnter(other); break;
				case Phase::Stay: script->OnTriggerStay(other); break;
				case Phase::Leave: script->OnTriggerLeave(other); break;
				}
			}
			// A script may have destroyed either object
			if (!objects->IsAlive(receiver) || !objects->IsAlive(other))
			{
				return;
			}
		}
	};
	auto notifyBoth = [&notify](const TriggerObjectPair& pair, Phase phase)
	{
		notify(pair.first, pair.second, phase);
		notify(pair.second, pair.first, phase);
	};

	std::vector<TriggerEvent> events;
	events.swap(m_pendingTriggers);
	std::set<TriggerObjectPair> entered;
	for (const auto& event : events)
	{
		notifyBoth(event.Objects, event.Entered ? Phase::Enter : Phase::Leave);
		if (event.Entered)
		{
			entered.insert(event.Objects);
		}
	}
	// Stay starts the frame after Enter. A copy, since scripts can change the scene (the map only changes during
	// the simulation, but it stays safe if that ever changes)
	if (m_triggerOverlaps.empty())
	{
		return;
	}
	std::vector<TriggerObjectPair> overlaps;
	overlaps.reserve(m_triggerOverlaps.size());
	for (const auto& [pair, count] : m_triggerOverlaps)
	{
		if (entered.find(pair) == entered.end())
		{
			overlaps.push_back(pair);
		}
	}
	for (const auto& pair : overlaps)
	{
		notifyBoth(pair, Phase::Stay);
	}
}

void PhysXManager::DispatchContacts()
{
	DispatchTriggers();
	if (m_pendingContacts.empty())
	{
		return;
	}
	std::vector<ContactEvent> contacts;
	contacts.swap(m_pendingContacts);

	auto notify = [](GameObject* receiver, GameObject* other, float impulse, const Math::Vector3& position)
	{
		if (receiver == nullptr || !ObjectManager::GetInstance()->IsAlive(receiver) || !receiver->IsActive())
		{
			return;
		}
		if (other && (!ObjectManager::GetInstance()->IsAlive(other) || !other->IsActive()))
		{
			other = nullptr;
		}
		const auto components = receiver->GetComponents();
		for (auto& comp : components)
		{
			if (auto scriptComponent = comp->Is<ScriptComponent>())
			{
				if (scriptComponent->GetScript())
				{
					scriptComponent->GetScript()->OnContact(other, impulse, position);
				}
			}
		}
	};

	for (const auto& contact : contacts)
	{
		notify(contact.ObjectA, contact.ObjectB, contact.Impulse, contact.Position);
		notify(contact.ObjectB, contact.ObjectA, contact.Impulse, contact.Position);
	}
}

void PhysXManager::ClearContacts()
{
	m_pendingContacts.clear();
	m_pendingTriggers.clear();
	m_triggerShapePairs.clear();
	m_triggerOverlaps.clear();
}

PxJoint* PhysXManager::CreateJoint(JointType type, PxRigidActor* actorA, PxRigidActor* actorB, const Math::Vector3& worldAnchor, const Math::Vector3& worldAxis)
{
	if (actorB == nullptr)
	{
		Logger::Error("CreateJoint needs at least one actor");
		return nullptr;
	}

	// Build a frame where the x axis is the joint axis, PhysX revolute joints rotate around x
	PxVec3 axis = Vector3ToPxVector3(worldAxis);
	if (axis.magnitudeSquared() < 0.0001f)
	{
		axis = PxVec3(0.0f, 1.0f, 0.0f);
	}
	axis.normalize();
	PxQuat rotation = PxShortestRotation(PxVec3(1.0f, 0.0f, 0.0f), axis);
	PxTransform worldFrame(Vector3ToPxVector3(worldAnchor), rotation);

	PxTransform localA = actorA ? actorA->getGlobalPose().getInverse() * worldFrame : worldFrame;
	PxTransform localB = actorB->getGlobalPose().getInverse() * worldFrame;

	PxJoint* joint = nullptr;
	switch (type)
	{
	case JointType::HingeJoint:
		joint = PxRevoluteJointCreate(*m_physics, actorA, localA, actorB, localB);
		break;
	case JointType::BallJoint:
		joint = PxSphericalJointCreate(*m_physics, actorA, localA, actorB, localB);
		break;
	case JointType::FixedJoint:
		joint = PxFixedJointCreate(*m_physics, actorA, localA, actorB, localB);
		break;
	}

	if (joint)
	{
		m_runtimeJoints.push_back(joint);
	}
	return joint;
}

void PhysXManager::ReleaseRuntimeJoints()
{
	for (auto* joint : m_runtimeJoints)
	{
		joint->release();
	}
	m_runtimeJoints.clear();
}

void PhysXManager::RegisterVehicle(VehicleComponent* vehicle)
{
	if (std::find(m_vehicles.begin(), m_vehicles.end(), vehicle) == m_vehicles.end())
	{
		m_vehicles.push_back(vehicle);
	}
}

void PhysXManager::UnregisterVehicle(VehicleComponent* vehicle)
{
	m_vehicles.erase(std::remove(m_vehicles.begin(), m_vehicles.end(), vehicle), m_vehicles.end());
}

void PhysXManager::RegisterInterpolatedBody(MeshComponent* body)
{
	if (std::find(m_interpolatedBodies.begin(), m_interpolatedBodies.end(), body) == m_interpolatedBodies.end())
	{
		m_interpolatedBodies.push_back(body);
	}
}

void PhysXManager::UnregisterInterpolatedBody(MeshComponent* body)
{
	m_interpolatedBodies.erase(std::remove(m_interpolatedBodies.begin(), m_interpolatedBodies.end(), body), m_interpolatedBodies.end());
}

void PhysXManager::RegisterInterpolatedBody(InterpolatedBody* body)
{
	if (std::find(m_otherInterpolatedBodies.begin(), m_otherInterpolatedBodies.end(), body) == m_otherInterpolatedBodies.end())
	{
		m_otherInterpolatedBodies.push_back(body);
	}
}

void PhysXManager::UnregisterInterpolatedBody(InterpolatedBody* body)
{
	m_otherInterpolatedBodies.erase(std::remove(m_otherInterpolatedBodies.begin(), m_otherInterpolatedBodies.end(), body), m_otherInterpolatedBodies.end());
}

void PhysXManager::TickSimulation(float deltaTime)
{
	const float fixedTimeStep = 1.0f / 120.0f;
	// Avoid the spiral of death after long frames, e.g. when the window is dragged
	deltaTime = std::min(deltaTime, 0.1f);
	m_fixedTimeAccumulator += deltaTime;
	m_accumulatedTime += deltaTime;
	while (m_fixedTimeAccumulator >= fixedTimeStep)
	{
		CpuScope("    Physics steps (each)");
		for (MeshComponent* body : m_interpolatedBodies)
		{
			body->CapturePreviousPose();
		}
		for (InterpolatedBody* body : m_otherInterpolatedBodies)
		{
			body->CapturePreviousPose();
			body->BeforeStep(fixedTimeStep);
		}
		for (VehicleComponent* vehicle : m_vehicles)
		{
			vehicle->StepVehicle(fixedTimeStep);
		}
		m_scene->simulate(fixedTimeStep);
		m_scene->fetchResults(true);
		m_fixedTimeAccumulator -= fixedTimeStep;
		m_lastSimulationTick = m_accumulatedTime;
	}
	// Vehicles are drawn between their last two steps by the time left over, the frame rate doesn't match 120 Hz
	const float alpha = std::clamp(m_fixedTimeAccumulator / fixedTimeStep, 0.0f, 1.0f);
	for (VehicleComponent* vehicle : m_vehicles)
	{
		vehicle->WriteInterpolatedTransforms(alpha);
	}
	for (MeshComponent* body : m_interpolatedBodies)
	{
		body->WriteInterpolatedPose(alpha);
	}
	for (InterpolatedBody* body : m_otherInterpolatedBodies)
	{
		body->WriteInterpolatedPose(alpha);
	}
	CpuScope("    Physics contacts + triggers");
	DispatchContacts();
}

PxRigidActor* PhysXManager::CreateActor(PhysicsType type, const Math::Matrix& transform)
{
	auto physXManager = PhysXManager::GetInstance();
	PxRigidActor* newActor = nullptr;
	
	if (type == PhysicsType::DynamicActor)
	{
		newActor = physXManager->GetPhysics()->createRigidDynamic(MatrixToPxTransform(transform));
	}
	else
	{
		newActor = physXManager->GetPhysics()->createRigidStatic(MatrixToPxTransform(transform));
	}
	physXManager->GetScene()->addActor(*newActor);
	return newActor;
}

PxRigidActor* PhysXManager::CreateActor(PxRigidActor* actor)
{
	PxRigidActor* newActor = nullptr;
	if (actor->is<PxRigidDynamic>())
	{
		newActor =
			PxCloneDynamic(*PhysXManager::GetInstance()->GetPhysics(), actor->getGlobalPose(), *actor->is<PxRigidDynamic>());
	}
	else
	{
		newActor =
			PxCloneStatic(*PhysXManager::GetInstance()->GetPhysics(), actor->getGlobalPose(), *actor->is<PxRigidStatic>());
	}
	PhysXManager::GetInstance()->GetScene()->addActor(*newActor);
	return newActor;
}

PxShape* PhysXManager::CreateBoxShape(const Math::Vector3& boxScale)
{
	PxBoxGeometry boxGeometry(PxVec3(boxScale.x, boxScale.y, boxScale.z));
	return GetPhysics()->createShape(boxGeometry, &m_defaultMaterial, true, m_defaultShapeFlag);
}

PxShape* PhysXManager::CreateSphereShape(float radius)
{
	PxSphereGeometry geometry(radius);
	return GetPhysics()->createShape(geometry, &m_defaultMaterial, true, m_defaultShapeFlag);
}

PxShape* PhysXManager::CreateTriangleShape(const std::shared_ptr<Mesh>& mesh, const Math::Vector3& scale)
{
	PxTriangleMeshGeometry triGeom;
	triGeom.triangleMesh = CreatePhysxTriangleMesh(mesh.get());
	triGeom.scale.scale.x = scale.x;
	triGeom.scale.scale.y = scale.y;
	triGeom.scale.scale.z = scale.z;
	auto shape = GetPhysics()->createShape(triGeom, &m_defaultMaterial, 1, true, m_defaultShapeFlag);
	return shape;
}

PxConvexMesh* PhysXManager::GetModelConvexMesh(const Model* model)
{
	std::lock_guard lock(m_convexCacheMutex);
	auto it = m_convexMeshCache.find(model);
	if (it != m_convexMeshCache.end())
	{
		return it->second;
	}
	PxConvexMesh* convexMesh = CreateConvexShape(const_cast<Model*>(model));
	m_convexMeshCache[model] = convexMesh; // the cache keeps one reference for the lifetime of the program
	return convexMesh;
}

PxShape* PhysXManager::CreateConvexTriangleShape(const std::shared_ptr<Model>& mesh, const Math::Vector3& scale)
{
	PxConvexMesh* convexMesh = GetModelConvexMesh(mesh.get());

	PxConvexMeshGeometry convexTriGeom;
	convexTriGeom.convexMesh = convexMesh;
	convexTriGeom.scale.scale.x = scale.x;
	convexTriGeom.scale.scale.y = scale.y;
	convexTriGeom.scale.scale.z = scale.z;
	auto shape =  GetPhysics()->createShape(convexTriGeom, &m_defaultMaterial, 1, true, m_defaultShapeFlag);
	return shape;
}


void PhysXManager::DecomposeForShape(const Math::Matrix& world, physx::PxTransform& pose, Math::Vector3& scale)
{
	scale = world.GetScale();
	Math::Matrix proper = world;
	const Math::Vector3 x(world.data[0][0], world.data[0][1], world.data[0][2]);
	const Math::Vector3 y(world.data[1][0], world.data[1][1], world.data[1][2]);
	const Math::Vector3 z(world.data[2][0], world.data[2][1], world.data[2][2]);
	if (x.Cross(y).Dot(z) < 0.0f)
	{
		for (int column = 0; column < 3; column++)
		{
			proper.data[0][column] = -proper.data[0][column];
		}
		scale.x = -scale.x;
	}
	pose = MatrixToPxTransform(proper);
}

PxTriangleMesh* PhysXManager::GetModelTriangleMesh(const Model* model)
{
	std::lock_guard lock(m_convexCacheMutex);
	if (auto it = m_triangleMeshCache.find(model); it != m_triangleMeshCache.end())
	{
		return it->second;
	}
	// One mesh of every submesh in model space (node transforms applied like the renderer does)
	Mesh merged("PhysicsMesh");
	std::function<void(const SubMesh&, const Math::Matrix&)> gather = [&](const SubMesh& subMesh, const Math::Matrix& parent)
	{
		const Math::Matrix matrix = subMesh.m_localMatrix * parent;
		if (subMesh.m_mesh && !subMesh.m_mesh->indices32.empty())
		{
			const uint32_t base = static_cast<uint32_t>(merged.vertexes.size());
			for (const auto& vertex : subMesh.m_mesh->vertexes)
			{
				Mesh::Vertex transformed = vertex;
				transformed.position = vertex.position.Transform(matrix);
				merged.vertexes.push_back(transformed);
			}
			for (uint32_t index : subMesh.m_mesh->indices32)
			{
				merged.indices32.push_back(base + index);
			}
		}
		for (const auto& child : subMesh.m_submeshes)
		{
			gather(child, matrix);
		}
	};
	gather(model->m_root, Math::Matrix());
	PxTriangleMesh* triangleMesh = merged.indices32.size() >= 3 ? CreatePhysxTriangleMesh(&merged) : nullptr;
	m_triangleMeshCache[model] = triangleMesh; // kept for the lifetime of the program, like the convex meshes
	return triangleMesh;
}

PxShape* PhysXManager::CreateModelTriangleShape(const std::shared_ptr<Model>& model, const Math::Vector3& scale)
{
	PxTriangleMesh* triangleMesh = GetModelTriangleMesh(model.get());
	if (!triangleMesh)
	{
		return nullptr;
	}
	PxTriangleMeshGeometry geometry;
	geometry.triangleMesh = triangleMesh;
	geometry.scale.scale = PxVec3(scale.x, scale.y, scale.z);
	return GetPhysics()->createShape(geometry, &m_defaultMaterial, 1, true, m_defaultShapeFlag);
}

PxTriangleMesh* PhysXManager::CreatePhysxTriangleMesh(Mesh* mesh) const
{
	const bool skipMeshCleanup = false;
	const bool skipEdgeData = false;
	const bool inserted = false;

	const int numTrisPerLeaf = 15;


	std::vector<PxVec3> vertices(mesh->vertexes.size());

	for (int i = 0; i < mesh->vertexes.size(); i++)
	{
		vertices[i].x = mesh->vertexes[i].position.x;
		vertices[i].y = mesh->vertexes[i].position.y;
		vertices[i].z = mesh->vertexes[i].position.z;
	}
	std::vector<uint32_t> flippedIndices = mesh->indices32;

	// Assuming each triangle has 3 indices, swap the second and third index in each triangle
	for (size_t i = 0; i < flippedIndices.size(); i += 3)
	{
		std::swap(flippedIndices[i + 1], flippedIndices[i + 2]);
	}

	PxTriangleMeshDesc meshDesc;
	meshDesc.points.count = (PxU32)mesh->vertexes.size();
	meshDesc.points.data = vertices.data();
	meshDesc.points.stride = sizeof(PxVec3);
	meshDesc.triangles.count = (PxU32)mesh->indices32.size() / 3;
	meshDesc.triangles.data = flippedIndices.data();
	meshDesc.triangles.stride = 3 * sizeof(uint32_t);
	PxCookingParams params = m_cookingParams;

	// Create BVH34 midphase
	params.midphaseDesc = PxMeshMidPhase::eBVH34;
	params.suppressTriangleMeshRemapTable = true;

	// If DISABLE_CLEAN_MESH is set, the mesh is not cleaned during the cooking. The input mesh must be valid. 
	// The following conditions are true for a valid triangle mesh :
	//  1. There are no duplicate vertices(within specified vertexWeldTolerance.See PxCookingParams::meshWeldTolerance)
	//  2. There are no large triangles(within specified PxTolerancesScale.)
	// It is recommended to run a separate validation check in debug/checked builds, see below.

	if (!skipMeshCleanup)
		params.meshPreprocessParams &= ~static_cast<PxMeshPreprocessingFlags>(PxMeshPreprocessingFlag::eDISABLE_CLEAN_MESH);
	else
		params.meshPreprocessParams |= PxMeshPreprocessingFlag::eDISABLE_CLEAN_MESH;

	// If eDISABLE_ACTIVE_EDGES_PRECOMPUTE is set, the cooking does not compute the active (convex) edges, and instead 
	// marks all edges as active. This makes cooking faster but can slow down contact generation. This flag may change 
	// the collision behavior, as all edges of the triangle mesh will now be considered active.
	if (!skipEdgeData)
		params.meshPreprocessParams &= ~static_cast<PxMeshPreprocessingFlags>(PxMeshPreprocessingFlag::eDISABLE_ACTIVE_EDGES_PRECOMPUTE);
	else
		params.meshPreprocessParams |= PxMeshPreprocessingFlag::eDISABLE_ACTIVE_EDGES_PRECOMPUTE;

	// Cooking mesh with less triangles per leaf produces larger meshes with better runtime performance
	// and worse cooking performance. Cooking time is better when more triangles per leaf are used.
	params.midphaseDesc.mBVH34Desc.numPrimsPerLeaf = numTrisPerLeaf;

#if defined(PX_CHECKED) || defined(PX_DEBUG)
	// If DISABLE_CLEAN_MESH is set, the mesh is not cleaned during the cooking. 
	// We should check the validity of provided triangles in debug/checked builds though.
	if (skipMeshCleanup)
	{
		PX_ASSERT(PxValidateTriangleMesh(params, meshDesc));
	}
#endif // DEBUG

	// The cooked mesh may either be saved to a stream for later loading, or inserted directly into PxPhysics.
	PxTriangleMesh* triangleMesh = nullptr; // I need to cache this 

	if (inserted)
	{
		triangleMesh = PxCreateTriangleMesh(params, meshDesc, m_physics->getPhysicsInsertionCallback());
	}
	else
	{
		PxDefaultMemoryOutputStream outBuffer;
		PxCookTriangleMesh(params, meshDesc, outBuffer);

		PxDefaultMemoryInputData stream(outBuffer.getData(), outBuffer.getSize());
		triangleMesh = m_physics->createTriangleMesh(stream);
	}

	//Logger::Info("\t -----------------------------------------------\n");
	//Logger::Info("\t Create triangle mesh with %i triangles: \n" +  (int)meshDesc.triangles.count);

	return triangleMesh;

}

void PhysXManager::GatherVerticesFromModel(std::vector<PxVec3>& vertices, SubMesh& subMesh, const Math::Matrix& parent)
{
	// The raw vertices made the hull of a model whose parts are placed by their nodes (scaled, turned) wrong
	const Math::Matrix matrix = subMesh.m_localMatrix * parent;
	if (subMesh.m_mesh)
	{
		for (auto& vertex : subMesh.m_mesh->vertexes)
		{
			const Math::Vector3 position = vertex.position.Transform(matrix);
			vertices.emplace_back(PxVec3{ position.x, position.y, position.z });
		}
	}

	for (auto& child : subMesh.m_submeshes)
	{
		GatherVerticesFromModel(vertices, child, matrix);
	}
}

PxConvexMesh* PhysXManager::CreateConvexShape(Model* model)
{
	std::vector<PxVec3> vertices;
	GatherVerticesFromModel(vertices, model->m_root);

	PxConvexMeshDesc convexMeshDesc;
	convexMeshDesc.points.count = (PxU32)vertices.size();
	convexMeshDesc.points.stride = sizeof(PxVec3);
	convexMeshDesc.points.data = vertices.data();

	convexMeshDesc.flags = PxConvexFlag::eCOMPUTE_CONVEX;

	// cook mesh to output stream

	PxDefaultMemoryOutputStream cookedMeshOutput;
	PxConvexMeshCookingResult::Enum cookingResult;
	if (!PxCookConvexMesh(PhysXManager::GetInstance()->GetCookingParams(), convexMeshDesc, cookedMeshOutput, &cookingResult))
		throw std::runtime_error::runtime_error("Could not cook convex mesh");

	// use output as input to convex mesh
	PxDefaultMemoryInputData cookedMeshInput(cookedMeshOutput.getData(), cookedMeshOutput.getSize());
	PxConvexMesh* convexMesh = PhysXManager::GetInstance()->GetPhysics()->createConvexMesh(cookedMeshInput);

	return convexMesh;
}

