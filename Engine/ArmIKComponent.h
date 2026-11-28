#pragma once
#include "Component.h"
#include "Matrix.h"
#include <string>
#include <vector>

class Model;
struct Skeleton;

// Two bone inverse kinematics for arms on the skinned model of the owner's mesh component. Every arm (upper arm,
// forearm and hand bone) reaches its hand for a target on top of whatever the animation plays: a bone of the same
// skeleton with an offset in that bone's space (the support hand on a rifle that hangs from the other hand), or a
// world position or transform set by a script. The elbow keeps the side the animation bends it to, unless a pole
// position is set. Bones between the three (twist bones) follow their parents. MeshComponent::UpdatePose applies it
// after hit reactions, an active ragdoll turns it off
class ArmIKComponent : public Component
{
public:
	struct Arm
	{
		std::string Name;      // Scripts refer to the arm by it, e.g. "Left"
		std::string UpperBone; // Shoulder joint
		std::string LowerBone; // Elbow joint
		std::string HandBone;  // Wrist joint, the bone that reaches the target
		// Bone of this skeleton the hand reaches for, empty = only targets set by scripts
		std::string TargetBone;
		// The hand's transform in the target bone's space
		Math::Matrix TargetOffset;
		float Weight = 1.0f;
		// The hand also turns to the target's rotation, off = it keeps the animated rotation
		bool MatchRotation = true;
	};

	ArmIKComponent(GameObject* owner);
	ArmIKComponent(GameObject* owner, ArmIKComponent* other);

	Component::Type GetComponentType() override { return Component::Type::ArmIK; }

	void Start() override;
	void Reset() override;
	void Update(float deltaTime) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
	// Arm whose target the viewport gizmo moves, -1 = none
	int GetEditedTarget() const { return m_editedTarget; }
	void SetEditedTarget(int arm) { m_editedTarget = arm; }
	// World transform of an arm's bone target in the current pose, false without one
	bool GetTargetWorld(int arm, Math::Matrix& world);
	// Sets the offset so the bone target is at a world transform
	void SetTargetWorld(int arm, const Math::Matrix& world);
#endif // EDITOR

	// Called by MeshComponent::UpdatePose: moves the arm bones of the local pose to their targets
	void ApplyPose(const Model& model, std::vector<Math::Matrix>& localPose);
	// Something to apply (an arm with weight and a target)
	bool IsActive() const;

	// Script control, arms are found by name. A world target replaces the bone target until it is cleared
	bool SetTarget(const std::string& arm, const Math::Vector3& position);
	bool SetTargetTransform(const std::string& arm, const Math::Matrix& world);
	bool ClearTarget(const std::string& arm);
	bool SetTargetBone(const std::string& arm, const std::string& bone, const Math::Matrix& offset);
	bool SetWeight(const std::string& arm, float weight, float fadeSeconds);
	float GetWeight(const std::string& arm) const;
	bool SetPole(const std::string& arm, const Math::Vector3& position);
	bool ClearPole(const std::string& arm);

	// Left and right arm found by bone names
	static std::vector<Arm> AutoSetup(const Model& model);
	// Moves the hand of a chain to a model space target (position, and rotation if matchRotation). The elbow bends
	// toward pole (model space) or keeps the side it is on. Returns false when the chain can't be solved
	static bool SolveTwoBone(const Skeleton& skeleton, std::vector<Math::Matrix>& localPose, int32_t upper, int32_t lower, int32_t hand,
		const Math::Matrix& target, float weight, bool matchRotation, const Math::Vector3* pole);

private:
	struct Runtime
	{
		bool HasWorldTarget = false;
		bool WorldRotation = false;
		Math::Matrix WorldTarget;
		bool HasPole = false;
		Math::Vector3 Pole;
		float TargetWeight = 1.0f;
		float WeightRate = 0.0f; // Change per second while fading
	};
	int FindArm(const std::string& name) const;
	void ResizeRuntime();

	std::vector<Arm> m_arms;
	std::vector<Runtime> m_runtime;
	std::vector<Arm> m_initialArms;
	bool m_started = false;

	// Pose before the arms were moved (model space), for capturing the hand in the editor
	std::vector<Math::Matrix> m_inputModel;
	const Model* m_inputModelOwner = nullptr;
#ifdef EDITOR
	int m_editedTarget = -1;
#endif // EDITOR
};
