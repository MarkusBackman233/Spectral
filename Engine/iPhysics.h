#pragma once
#include "Vector3.h"
#include <vector>


class Component;
class GameObject;

namespace Physics
{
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

	// Raycast only against specific component
	RaycastHit RaycastComponent(const Math::Vector3& origin,const Math::Vector3& direction, float maxDistance, Component* component);

	// Returns every game object with a physics actor overlapping the sphere
	std::vector<GameObject*> OverlapSphere(const Math::Vector3& center, float radius);
};
