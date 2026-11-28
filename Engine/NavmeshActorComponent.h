#pragma once
#include "Component.h"
#include "PhysXManager.h"
#include "DetourCrowd.h"
#include <algorithm>
class NavmeshActorComponent :
    public Component
{
public:
	NavmeshActorComponent(GameObject* owner);
	NavmeshActorComponent(GameObject* owner, NavmeshActorComponent* characterControllerComponent);
	Component::Type GetComponentType() override { return Component::Type::NavmeshActor; };
	~NavmeshActorComponent();

	void Start() override;
	void Reset() override;
	void OnActiveChanged(bool active) override { if (!active) SetEnabled(false); }
	void Update(float deltaTime) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

	void SetTarget(const Math::Vector3& target);
	bool HasTarget() const;
	void Stop();
	void SetMaxSpeed(float speed);
	float GetMaxSpeed() const { return m_agentParams.maxSpeed; }
	Math::Vector3 GetVelocity() const;
	float GetDistanceToTarget() const;

	// Makes the actor face a position instead of its movement direction
	void SetLookTarget(const Math::Vector3& target);
	void ClearLookTarget();

	// A disabled actor is removed from the crowd and stops controlling the transform, used e.g. on death
	void SetEnabled(bool enabled);
	bool IsEnabled() const { return m_enabled; }

	// How fast the actor turns towards its look target or walking direction (share of the remaining angle per second)
	void SetTurnRate(float rate) { m_turnRate = std::max(rate, 0.0f); }
	float GetTurnRate() const { return m_turnRate; }

	dtCrowdAgentParams GetAgentParams() const;

private:
	dtCrowdAgentParams m_agentParams;
	void CreateAgent();
	float m_yrot{};

	Math::Vector3 m_target;
	bool m_hasTarget{};

	Math::Vector3 m_lookTarget;
	bool m_hasLookTarget{};
	bool m_enabled = true;

	bool m_lookAtWalkDir = true;

	Math::Vector3 m_velocity;

	int m_agentId = -1;

	float m_turnRate = 2.0f;
	// Speed and turn rate set by scripts while playing are put back on Reset
	dtCrowdAgentParams m_initialParams{};
	float m_initialTurnRate = 2.0f;
	bool m_hasInitialState = false;
};

