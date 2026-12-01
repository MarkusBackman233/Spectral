#pragma once
#include "Vector3.h"
#include <vector>


class Component;
class GameObject;

namespace Physics
{
	// A component that owns a simulated body and is drawn between the last two physics steps
	// (PhysXManager::RegisterInterpolatedBody, like simulated mesh components)
	class InterpolatedBody
	{
	public:
		virtual ~InterpolatedBody() = default;
		virtual void CapturePreviousPose() = 0;
		virtual void WriteInterpolatedPose(float alpha) = 0;
		// Before every fixed simulation step (forces of its own, e.g. a log's rolling resistance)
		virtual void BeforeStep(float stepTime) {}
	};

	struct RaycastHit
	{
		bool hasHit = false;
		Math::Vector3 position;
		Math::Vector3 normal;
		float distance = 0.0f;
		GameObject* gameObject = nullptr;
	};

	void Simulate(float deltaTime);
	RaycastHit Raycast(const Math::Vector3& origin,const Math::Vector3& direction, float maxDistance);

	// Raycast that ignores every actor owned by the given game object (or its hierarchy root)
	RaycastHit RaycastIgnore(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, GameObject* ignore);

	// Raycast against static actors only (level meshes, brushes, terrain, painted detail collision): loose bodies,
	// vehicles and characters are ignored, e.g. a chase camera that shouldn't jump in front of crates
	RaycastHit RaycastStatic(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance);

	// Raycast only against specific component
	RaycastHit RaycastComponent(const Math::Vector3& origin,const Math::Vector3& direction, float maxDistance, Component* component);

	// Returns every game object with a physics actor overlapping the sphere
	std::vector<GameObject*> OverlapSphere(const Math::Vector3& center, float radius);
};
