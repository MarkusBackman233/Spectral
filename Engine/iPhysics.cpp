#include "iPhysics.h"
#include "PhysXManager.h"
#include "TerrainComponent.h"
#include "GameObject.h"
#include <unordered_set>



using namespace physx;

class ActorFilterCallback : public PxQueryFilterCallback
{
public:
    PxRigidActor* targetActor;

    ActorFilterCallback(PxRigidActor* actor)
        : targetActor(actor)
    {
    }

    PxQueryHitType::Enum preFilter(
        const PxFilterData& filterData,
        const PxShape* shape,
        const PxRigidActor* actor,
        PxHitFlags& queryFlags) override
    {
        if (actor == targetActor)
            return PxQueryHitType::eBLOCK;

        return PxQueryHitType::eNONE;
    }

    PxQueryHitType::Enum postFilter(
        const PxFilterData&,
        const PxQueryHit&,
        const PxShape*,
        const PxRigidActor*) override
    {
        return PxQueryHitType::eNONE;
    }
};

// Ignores every actor that belongs to the hierarchy of a game object
class IgnoreObjectFilterCallback : public PxQueryFilterCallback
{
public:
    GameObject* ignoredRoot;

    IgnoreObjectFilterCallback(GameObject* ignore)
        : ignoredRoot(ignore ? ignore->GetRootGameObject() : nullptr)
    {
    }

    PxQueryHitType::Enum preFilter(
        const PxFilterData& filterData,
        const PxShape* shape,
        const PxRigidActor* actor,
        PxHitFlags& queryFlags) override
    {
        if ((shape->getQueryFilterData().word0 & filterData.word0) == 0)
            return PxQueryHitType::eNONE;

        GameObject* owner = static_cast<GameObject*>(actor->userData);
        if (owner && ignoredRoot && owner->GetRootGameObject() == ignoredRoot)
            return PxQueryHitType::eNONE;

        return PxQueryHitType::eBLOCK;
    }

    PxQueryHitType::Enum postFilter(
        const PxFilterData&,
        const PxQueryHit&,
        const PxShape*,
        const PxRigidActor*) override
    {
        return PxQueryHitType::eBLOCK;
    }
};

namespace
{
    Physics::RaycastHit ToRaycastHit(const PxRaycastBuffer& buffer)
    {
        Physics::RaycastHit hit{};
        hit.hasHit = buffer.hasBlock;
        if (buffer.hasBlock)
        {
            hit.position = PhysXManager::PxVector3ToVector3(buffer.block.position);
            hit.normal = PhysXManager::PxVector3ToVector3(buffer.block.normal);
            hit.distance = buffer.block.distance;
            hit.gameObject = buffer.block.actor ? static_cast<GameObject*>(buffer.block.actor->userData) : nullptr;
        }
        return hit;
    }

    bool PrepareDirection(const Math::Vector3& direction, PxVec3& outDirection)
    {
        outDirection = PhysXManager::Vector3ToPxVector3(direction);
        if (outDirection.magnitudeSquared() < 0.000001f)
        {
            return false;
        }
        outDirection.normalize();
        return true;
    }
}


void Physics::Simulate(float deltaTime)
{

	PhysXManager::GetInstance()->TickSimulation(deltaTime);
}
Physics::RaycastHit Physics::Raycast(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance)
{
    PxVec3 unitDirection;
    if (!PrepareDirection(direction, unitDirection) || maxDistance <= 0.0f)
    {
        return RaycastHit{};
    }

	PxQueryFilterData filterData = PxQueryFilterData();
	filterData.data.word0 = 1;

	PxRaycastBuffer pxhit;
	PhysXManager::GetInstance()->GetScene()->raycast(PhysXManager::Vector3ToPxVector3(origin), unitDirection, maxDistance, pxhit, PxHitFlag::eDEFAULT, filterData);
	return ToRaycastHit(pxhit);
}

Physics::RaycastHit Physics::RaycastIgnore(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, GameObject* ignore)
{
    PxVec3 unitDirection;
    if (!PrepareDirection(direction, unitDirection) || maxDistance <= 0.0f)
    {
        return RaycastHit{};
    }

    PxQueryFilterData filterData = PxQueryFilterData();
    filterData.data.word0 = 1;
    filterData.flags |= PxQueryFlag::ePREFILTER;

    IgnoreObjectFilterCallback filter(ignore);
    PxRaycastBuffer pxhit;
    PhysXManager::GetInstance()->GetScene()->raycast(PhysXManager::Vector3ToPxVector3(origin), unitDirection, maxDistance, pxhit, PxHitFlag::eDEFAULT, filterData, &filter);
    return ToRaycastHit(pxhit);
}



Physics::RaycastHit Physics::RaycastStatic(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance)
{
    PxVec3 unitDirection;
    if (!PrepareDirection(direction, unitDirection) || maxDistance <= 0.0f)
    {
        return RaycastHit{};
    }
    // eSTATIC without eDYNAMIC: only PxRigidStatic actors are tested
    PxQueryFilterData filterData(PxQueryFlag::eSTATIC);
    filterData.data.word0 = 1;
    PxRaycastBuffer pxhit;
    PhysXManager::GetInstance()->GetScene()->raycast(PhysXManager::Vector3ToPxVector3(origin), unitDirection, maxDistance, pxhit, PxHitFlag::eDEFAULT, filterData);
    return ToRaycastHit(pxhit);
}

Physics::RaycastHit Physics::RaycastComponent(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, Component* component)
{

    PxRigidActor* actor = nullptr;


    if (auto terrain = dynamic_cast<TerrainComponent*>(component))
    {
        actor = terrain->GetActor();
    }


    PxRaycastBuffer pxhit;

    ActorFilterCallback filter(actor);

    PxQueryFilterData filterData;
    filterData.flags |= PxQueryFlag::ePREFILTER;

    bool status = PhysXManager::GetInstance()->GetScene()->raycast(
        PhysXManager::Vector3ToPxVector3(origin),
        PhysXManager::Vector3ToPxVector3(direction),
        maxDistance,
        pxhit,
        PxHitFlag::eDEFAULT,
        filterData,
        &filter
    );

    RaycastHit hit{};

    hit.hasHit = status;
    if (status)
    {
        hit.position = PhysXManager::PxVector3ToVector3(pxhit.getAnyHit(0).position);
        hit.normal = PhysXManager::PxVector3ToVector3(pxhit.getAnyHit(0).normal);
        hit.distance = pxhit.getAnyHit(0).distance;
    }


	return hit;
}

std::vector<GameObject*> Physics::OverlapSphere(const Math::Vector3& center, float radius)
{
    std::vector<GameObject*> result;
    if (radius <= 0.0f)
    {
        return result;
    }

    const PxU32 maxHits = 128;
    PxOverlapHit hitBuffer[maxHits];
    PxOverlapBuffer overlap(hitBuffer, maxHits);

    PxQueryFilterData filterData;
    filterData.data.word0 = 1;
    filterData.flags = PxQueryFlag::eSTATIC | PxQueryFlag::eDYNAMIC | PxQueryFlag::eNO_BLOCK;

    PxSphereGeometry sphere(radius);
    PxTransform pose(PhysXManager::Vector3ToPxVector3(center));
    PhysXManager::GetInstance()->GetScene()->overlap(sphere, pose, overlap, filterData);

    std::unordered_set<GameObject*> uniqueObjects;
    for (PxU32 i = 0; i < overlap.getNbTouches(); i++)
    {
        const PxOverlapHit& hit = overlap.getTouch(i);
        GameObject* owner = hit.actor ? static_cast<GameObject*>(hit.actor->userData) : nullptr;
        if (owner && uniqueObjects.insert(owner).second)
        {
            result.push_back(owner);
        }
    }
    return result;
}
