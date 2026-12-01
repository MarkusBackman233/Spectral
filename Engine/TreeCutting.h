#pragma once
#include "Component.h"
#include "iPhysics.h"
#include "Vector3.h"
#include "Matrix.h"
#include <memory>
#include <string>
#include <vector>

class GameObject;
class Model;
class DefaultMaterial;
namespace physx
{
	class PxRigidActor;
	class PxD6Joint;
}

// Cuttable trees (Docs/Vegetation.md, "Felling and cutting trees"). Works on the tree generator's models: painted on a
// terrain, or shown by a mesh component. Nothing has to be set up, the branches are read from the model's LOD 0 bark
// mesh (every branch is one tube of rings) and every leaf card goes with the branch nearest to it.
//
// Cutting a standing tree fells it: a static stump stays, the rest becomes a simulated trunk, and every main branch is
// its own body held to the trunk by a joint with a spring (it bends back) and a break force and torque (a hard landing
// snaps it off). A felled trunk can be cut again, square to its length where the ray hits. Cutting a branch takes the
// whole branch off (one growing out of a log comes off at its base): it falls, collides only with static geometry and
// fades away after BranchFadeDelay. Every piece is a GameObject (spawned, removed when the game stops) with a mesh
// component and a TreePieceComponent that owns the PhysX body. Painted trees removed this way come back when the game
// stops.
namespace TreeCutting
{
	struct Settings
	{
		float WoodDensity = 700.0f;		// kg per cubic meter
		float BranchStrength = 18.0f;	// A branch joint breaks at this many times the branch's own weight (force and torque)
		float BranchStiffness = 1.4f;	// Hz the branches spring back at
		float BranchDamping = 0.25f;	// Of critical damping
		float BranchSwing = 35.0f;		// Degrees a branch bends before its joint stops it
		float MinBranchRadius = 0.025f;	// Meters at the base: thinner main branches stay part of the trunk
		float TopBranchCull = 0.35f;	// Felling drops main branches thinner than this share of the thickest one (the top of
										// the crown, with their twigs and leaves) and the trunk above them. 0 = keep all
		float MinPieceLength = 0.3f;	// Meters, shorter pieces aren't cut off
		float CutGap = 0.04f;			// Meters of wood a cut takes out (each side is that much shorter / 2), shows the cut
		float FellPush = 0.8f;			// m/s the top of a felled tree is pushed along the cut direction
		float MaxAimDistance = 0.4f;	// Meters a hit may be off a trunk's or branch's surface (leaves, bark detail)
		float BranchFadeDelay = 8.0f;	// Seconds a cut off branch lies there before it fades
		float BranchFadeTime = 2.0f;	// Seconds it fades over, then it is removed
		// Logs: torque against rolling, as this share of the log's weight at its radius (bark, stubs, soil). Together with
		// the uneven collision outline a log only keeps rolling down slopes steeper than about atan of this (22 degrees)
		float RollingResistance = 0.4f;
	};
	Settings& GetSettings();

	// Can the tree generator's model be cut (its branches are readable)? Cached per model
	bool IsCuttable(const std::shared_ptr<Model>& model);

	// Ray casts (Physics::RaycastIgnore) and cuts what it hits: a standing tree is felled at the hit's height, a log is
	// cut in two at the hit, a branch still on the tree comes off (loose branches can't be cut). False when the ray hits no tree or the cut would leave a piece shorter than MinPieceLength
	bool Cut(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, GameObject* ignore = nullptr);
	// The same test without cutting (prompts). reason: when the ray hits a tree that can't be cut there, why ("Too short
	// to cut", "A stump can't be cut", "Too close to the ground to cut"...), empty when it can or nothing cuttable is hit
	bool CanCut(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, GameObject* ignore = nullptr, std::string* reason = nullptr);

	struct FelledTree;
}

// One piece of a felled tree: parts of branches (a stretch of one branch plus the branches growing out of it there) as
// one rigid body. Created by TreeCutting only, while the game plays
class TreePieceComponent : public Component, public Physics::InterpolatedBody
{
public:
	TreePieceComponent(GameObject* owner);
	~TreePieceComponent() override;

	Component::Type GetComponentType() override { return Component::Type::TreePiece; }
	std::string GetComponentName() override { return "Tree Piece Component"; }
	void Reset() override;
	void Update(float deltaTime) override;
	void OnActiveChanged(bool active) override;
	void CapturePreviousPose() override;
	void WriteInterpolatedPose(float alpha) override;
	void BeforeStep(float stepTime) override;
#ifdef EDITOR
	void ComponentEditor() override;
#endif

	bool IsStump() const { return m_static; }
	bool IsAttached() const; // A branch still held by its joint
	bool IsCutOff() const { return m_cutOff; } // A branch cut off the tree: falls, touches only static geometry, fades
	bool HadJoint() const { return m_joint != nullptr; } // Held, or its joint broke
	float GetMass() const { return m_mass; }
	float GetLength() const; // Of its main part, meters
	physx::PxRigidActor* GetActor() const { return m_actor; }
	// Moves the piece (its object and body, scale ignored) and stops it. Joints to it let go
	void SetPose(const Math::Matrix& world);

	// A stretch [Start, End] of a branch (along it, in the model's units: the tree at scale 1)
	struct Part
	{
		int Branch = -1;
		float Start = 0.0f;
		float End = 0.0f;
	};

private:
	friend class TreeCutter;
	void ReleasePhysics();

	std::shared_ptr<TreeCutting::FelledTree> m_tree;
	std::vector<Part> m_parts; // m_parts[0] is the main part, the others start at their branch's base
	Math::Vector3 m_offset;	   // Tree space point (at the tree's scale) the object's origin is at
	physx::PxRigidActor* m_actor = nullptr;
	physx::PxD6Joint* m_joint = nullptr;		 // To m_jointParent (branches on the trunk)
	TreePieceComponent* m_jointParent = nullptr;
	bool m_static = false;
	float m_mass = 0.0f;
	float m_previousPose[7] = {};
	bool m_hasPreviousPose = false;
	bool m_wasAwake = true;
	bool m_cutOff = false;
	Math::Vector3 m_rollAxis;	// Logs: along the log in the actor's space, rolling is turning about it
	float m_rollRadius = 0.0f;	// 0 = no rolling resistance (branches, stumps)
	float m_cutOffTime = 0.0f;
	std::vector<std::shared_ptr<DefaultMaterial>> m_fadeMaterials; // Per piece copies while it fades
	std::vector<float> m_fadeCutoffs; // Their shaders' AlphaCutoff to start from (leaves), -1 = none
};
