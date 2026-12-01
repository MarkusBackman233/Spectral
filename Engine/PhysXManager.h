#pragma once
#include "pch.h"
#include <mutex>
#include "PxPhysicsAPI.h"
#include <foundation/PxFoundation.h>
#include <extensions/PxDefaultErrorCallback.h>
#include <extensions/PxDefaultAllocator.h>
#include <cooking/PxCooking.h>
#include "Vector3.h"
#include "Matrix.h"
#include "iPhysics.h"
class Mesh;
class Model;
class GameObject;
class VehicleComponent;
class MeshComponent;
struct SubMesh;
using namespace physx;

class PhysXManager : public PxSimulationEventCallback
{
public:

	enum PhysicsType
	{
		StaticActor,
		DynamicActor,
		VehicleActor,
		NoCollision,
		// Kinematic trigger volume (convex hull): reports overlaps to scripts, nothing collides with it
		Trigger,
	};

	enum JointType
	{
		HingeJoint,
		BallJoint,
		FixedJoint,
	};

	enum PhysicsShape
	{
		Box,
		Sphere,
		TriangleMesh,
		ConvexMesh,
	};

	static std::unordered_map<PhysicsShape, std::string> PhysicsShapeToString;


	// Simulation filter word0 bits (CustomFilterShader)
	static constexpr PxU32 FilterStaticOnly = 1; // Collides with static actors only

	enum CollisionGroup
	{
		GROUP_DEFAULT,
		GROUP_DYNAMIC,
		GROUP_STATIC,
	};

	// True once the PhysX objects are released at exit. Components destroyed after that (e.g. kept alive by the
	// editor's play snapshots) must not touch their actors anymore
	static bool IsShutDown() { return s_shutDown; }
	static PhysXManager* GetInstance() {
		static PhysXManager instance;
		return &instance;
	}

	PxScene* GetScene() { return m_scene; }
	PxPhysics* GetPhysics() { return m_physics; }
	const PxCookingParams& GetCookingParams() const { return m_cookingParams; }

	void TickSimulation(float deltaTime);

	PxRigidActor* CreateActor(PhysicsType type, const Math::Matrix& transform);
	PxRigidActor* CreateActor(PxRigidActor* actor);
	PxShape* CreateBoxShape(const Math::Vector3& boxScale);
	PxShape* CreateSphereShape(float radius);
	PxShape* CreateTriangleShape(const std::shared_ptr<Mesh>& mesh, const Math::Vector3& scale = Math::Vector3());

	PxShape* CreateConvexTriangleShape(const std::shared_ptr<Model>& mesh, const Math::Vector3& scale = Math::Vector3());
	// The model's triangles as a concave collision mesh (static or kinematic actors only, PhysX doesn't simulate
	// dynamic triangle meshes). Every submesh with its node transform, cooked once per model. A negative scale
	// (mirrored object) is fine here
	PxShape* CreateModelTriangleShape(const std::shared_ptr<Model>& model, const Math::Vector3& scale = Math::Vector3(1.0f, 1.0f, 1.0f));
	PxTriangleMesh* GetModelTriangleMesh(const Model* model);
	// The convex hull dynamic mesh components collide with, cooked once per model
	PxConvexMesh* GetModelConvexMesh(const Model* model);
	// Pose and mesh scale of a world matrix. A mirrored matrix has no rotation: its x axis is flipped for the pose
	// and the scale's x is negative, so triangle meshes come out mirrored like the rendered model
	static void DecomposeForShape(const Math::Matrix& world, physx::PxTransform& pose, Math::Vector3& scale);

	PxTriangleMesh* CreatePhysxTriangleMesh(Mesh* mesh) const;
	PxConvexMesh* CreateConvexShape(Model* model);

	// Every submesh's vertices in model space, with the submesh transforms like the renderer and the triangle mesh
	void GatherVerticesFromModel(std::vector<PxVec3>& vertices, SubMesh& subMesh, const Math::Matrix& parent = Math::Matrix());


	void DetachShapesFromActor(PxRigidActor* actor);

	physx::PxMaterial* GetDefaultMaterial() { return m_defaultMaterial; }

	static physx::PxTransform MatrixToPxTransform(const Math::Matrix& transform);
	// Takes an actor out of the scene or puts it back (objects switched off and on), null and repeated calls are fine
	static void SetActorInScene(physx::PxActor* actor, bool inScene);
	static Math::Vector3 PxVector3ToVector3(const physx::PxExtendedVec3& vector);
	static Math::Vector3 PxVector3ToVector3(const physx::PxVec3& vector);
	static physx::PxVec3 Vector3ToPxVector3(const Math::Vector3& vector);

	float GetLastSimulationTick() const;
	float GetTimeSinceLastSimulationTick() const;

	PxControllerManager* GetControllerManager();

	// Vehicles are stepped before every fixed simulation step (VehicleComponent::StepVehicle)
	void RegisterVehicle(VehicleComponent* vehicle);
	void UnregisterVehicle(VehicleComponent* vehicle);
	// Simulated mesh bodies drawn between their last two steps (MeshComponent::CapturePreviousPose / WriteInterpolatedPose)
	void RegisterInterpolatedBody(MeshComponent* body);
	void UnregisterInterpolatedBody(MeshComponent* body);
	// Other components that own a simulated actor (tree pieces) and are drawn the same way
	using InterpolatedBody = Physics::InterpolatedBody;
	void RegisterInterpolatedBody(InterpolatedBody* body);
	void UnregisterInterpolatedBody(InterpolatedBody* body);

	// Joints created at runtime, released when the simulation is reset
	PxJoint* CreateJoint(JointType type, PxRigidActor* actorA, PxRigidActor* actorB, const Math::Vector3& worldAnchor, const Math::Vector3& worldAxis);
	void ReleaseRuntimeJoints();

	// Contacts are collected during the simulation and dispatched to scripts after it, since the scene can not be modified inside the callback
	void DispatchContacts();
	void ClearContacts();
	// Overlaps of trigger volumes, OnTriggerEnter / OnTriggerLeave from the queued events and OnTriggerStay for every
	// pair that is still overlapping. Called by DispatchContacts
	void DispatchTriggers();

protected:
	void onContact(const PxContactPairHeader& pairHeader, const PxContactPair* pairs, PxU32 nbPairs) override;

	void onTrigger(PxTriggerPair* pairs, PxU32 count) override;
	void onConstraintBreak(PxConstraintInfo*, PxU32) override {}
	void onWake(PxActor**, PxU32) override {}
	void onSleep(PxActor**, PxU32) override {}
	void onAdvance(const PxRigidBody* const*, const PxTransform*, const PxU32) override {}

private:
	PhysXManager();
	~PhysXManager();
	PxDefaultAllocator m_allocator;
	PxDefaultErrorCallback m_errorCallback;
	PxFoundation* m_foundation					= nullptr;
	PxPhysics* m_physics						= nullptr;
	PxScene* m_scene							= nullptr;
	PxDefaultCpuDispatcher* m_dispatcher		= nullptr;
	PxControllerManager* m_controllerManager	= nullptr;
	PxCookingParams m_cookingParams{ PxTolerancesScale() };
	physx::PxMaterial* m_defaultMaterial;
	PxShapeFlags m_defaultShapeFlag;


	float m_lastSimulationTick;
	float m_accumulatedTime;
	float m_fixedTimeAccumulator;

	struct ContactEvent
	{
		GameObject* ObjectA;
		GameObject* ObjectB;
		float Impulse;
		Math::Vector3 Position;
	};
	std::vector<ContactEvent> m_pendingContacts;

	// Trigger pairs are tracked per shape pair, because a lost pair of a released shape can't be dereferenced, and
	// counted per object pair so an object made of several bodies (ragdoll) enters and leaves once
	using TriggerShapePair = std::pair<const PxShape*, const PxShape*>;
	using TriggerObjectPair = std::pair<GameObject*, GameObject*>; // trigger, other
	struct TriggerEvent
	{
		TriggerObjectPair Objects;
		bool Entered;
	};
	void RemoveTriggerShapePair(const TriggerShapePair& shapes);
	std::map<TriggerShapePair, TriggerObjectPair> m_triggerShapePairs;
	std::map<TriggerObjectPair, int> m_triggerOverlaps;
	std::vector<TriggerEvent> m_pendingTriggers;
	std::vector<PxJoint*> m_runtimeJoints;
	std::vector<VehicleComponent*> m_vehicles;
	std::vector<MeshComponent*> m_interpolatedBodies;
	std::vector<InterpolatedBody*> m_otherInterpolatedBodies;
	std::unordered_map<const Model*, PxConvexMesh*> m_convexMeshCache;
	std::unordered_map<const Model*, PxTriangleMesh*> m_triangleMeshCache;
	std::mutex m_convexCacheMutex;
	static inline bool s_shutDown = false;
};
