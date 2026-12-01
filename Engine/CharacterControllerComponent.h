#pragma once
#include "Component.h"
#include "PhysXManager.h"

class CharacterControllerComponent :
    public Component, public PxUserControllerHitReport
{
public:
	CharacterControllerComponent(GameObject* owner);
	CharacterControllerComponent(GameObject* owner, CharacterControllerComponent* characterControllerComponent);
	Component::Type GetComponentType() override { return Component::Type::CharacterController; };
	~CharacterControllerComponent();

	void Start() override;
	void Reset() override;
	void OnActiveChanged(bool active) override;
	void Update(float deltaTime) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

	bool IsOnGround() const;
	bool HitCeiling() const;
	// Displacement is consumed by the next update
	void Move(const Math::Vector3& displacement);
	void Teleport(const Math::Vector3& position);
	// How fast the capsule actually moved in the last update (after sliding along walls), not the requested move
	Math::Vector3 GetVelocity() const { return m_velocity; }

	// How hard the character pushes dynamic objects it walks into
	void SetPushStrength(float strength) { m_pushStrength = strength; }
	// Off: the capsule neither collides nor is hit by rays and Move does nothing (Teleport still works), e.g. while the
	// character sits in a vehicle. Back on when the game restarts
	void SetCollisionEnabled(bool enabled);
	bool IsCollisionEnabled() const { return m_collisionEnabled; }


	float GetHeight();
	void SetHeight(float height);

	// PxUserControllerHitReport
	void onShapeHit(const PxControllerShapeHit& hit) override;
	void onControllerHit(const PxControllersHit& hit) override {}
	void onObstacleHit(const PxControllerObstacleHit& hit) override {}

private:
	void ReleaseController();
	void ApplyShapeFlags();
	bool m_collisionEnabled = true;

	PxController* m_controller;
	Math::Vector3 m_moveDisplacement;
	Math::Vector3 m_velocity;

	bool m_isOnGround;
	bool m_hitCeiling;
	float m_pushStrength;
	float m_stepOffset;
	float m_slopeLimitDegrees;

	float m_currentHeight;
};
