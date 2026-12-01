#pragma once
#include "Component.h"
#include "Vector3.h"
#include <string>
#include <vector>

namespace physx { class PxD6Joint; class PxRigidDynamic; }
class GrabbableComponent;

// Picks up and carries objects with a Grabbable Component. Put it on the object you look through (the player's camera):
// its position is where it reaches from and its front the view. A held body hangs on a PhysX D6 joint whose springs
// pull the body's center of mass to a point in front of the grabber and its rotation to one kept relative to the
// grabber's heading. The springs are limited by Max Force / Max Torque, so the body's mass decides how it handles:
// light things snap to the hold point, heavy ones lag, sag and turn slowly, and are thrown slower (Throw Impulse).
// With Built-In Controls on (the default) the component reads the keys itself while playing: Grab Key picks up the
// grabbable under the crosshair (or drops it), Rotate Key held turns it with the mouse, the scroll wheel moves it
// nearer / further, Throw Key throws it. Lua can do the same (Grab / Release / Throw / Rotate / SetHoldDistance).
// Bodies heavier than Max Mass are dragged instead (Allow Drag): a spring from the point the view ray hit pulls that
// point towards the hold point, the body turns about it freely. When the spring has to pull harder than Drag Break Force
// it lets go: too heavy to move. GetMoveSpeedFactor tells a player script how much to slow down while carrying or dragging
class GrabberComponent : public Component
{
public:
	struct Settings
	{
		float Reach = 3.0f;				// m from the grabber to the object's surface to pick it up
		float MinHoldDistance = 0.9f;	// m from the grabber to the center of mass, the scroll wheel stays between these
		float MaxHoldDistance = 3.0f;
		float ScrollStep = 0.15f;		// m per wheel notch
		float MaxMass = 80.0f;			// kg, heavier bodies can't be picked up
		float MaxForce = 900.0f;		// N the joint can pull with (holding a body up takes mass * 9.81 of it)
		float MaxTorque = 300.0f;		// Nm the joint can turn with
		float Frequency = 6.0f;			// Hz, how stiffly bodies follow when the force limit isn't reached
		float Damping = 1.0f;			// damping ratio, 1 = no overshoot
		float BreakDistance = 1.2f;		// m, dropped when it stays this far from the hold point (stuck behind something)
		float RotateSpeed = 0.3f;		// degrees per pixel of mouse movement while rotating
		float ThrowImpulse = 120.0f;	// N s: speed = impulse / mass, at most Max Throw Speed
		float MaxThrowSpeed = 12.0f;	// m/s
		bool AllowDrag = true;			// heavier than Max Mass: dragged by the grabbed point instead of lifted
		float DragStiffness = 3000.0f;	// N per meter the drag spring is stretched
		float DragDamping = 0.7f;		// damping ratio of the drag spring
		float DragBreakForce = 2500.0f;	// N: when the spring pulls harder than this (for 0.25 s) it lets go, too heavy
		float LiftSpeed = 0.6f;			// walking speed multiplier carrying something of Max Mass (lighter: nearer 1)
		float DragSpeed = 0.45f;		// walking speed multiplier while dragging (lower still as the spring strains)
		bool BuiltInControls = true;
		bool HoldToCarry = false;		// off: Grab Key toggles, on: carried while the key is held
		std::string GrabKey = "e";
		std::string RotateKey = "r";
		std::string ThrowKey = "mouse1";
	};

	GrabberComponent(GameObject* owner);
	GrabberComponent(GameObject* owner, GrabberComponent* other);
	~GrabberComponent();
	Component::Type GetComponentType() override { return Component::Type::Grabber; }

	void Reset() override;
	void Update(float deltaTime) override;
	void OnActiveChanged(bool active) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif

	// The grabbable object under the crosshair within Reach (the first thing the view ray hits), or null
	GameObject* GetAimedObject() const;
	// Picks up what is aimed at / the given object wherever it is (true when held). Fails for objects without a
	// Grabbable Component, bodies that aren't simulated or are heavier than Max Mass
	bool Grab();
	bool Grab(GameObject* object);
	// Grab(object) would lift it: it has a Grabbable with a simulated body no heavier than Max Mass (prompts)
	bool CanGrab(GameObject* object) const;
	// Grab(object) would drag it: a grabbable body heavier than Max Mass and Allow Drag on. Whether it moves is found by
	// trying (Drag Break Force)
	bool CanDrag(GameObject* object) const;
	bool IsDragging() const { return m_joint != nullptr && m_dragging; }
	// Dragging: the spring's pull / Drag Break Force (1 = about to let go), 0 otherwise
	float GetStrain() const { return IsDragging() ? m_strain : 0.0f; }
	// Walking speed multiplier for the player: 1 empty handed, down to Lift Speed carrying Max Mass, Drag Speed (lower
	// as the spring strains) dragging
	float GetMoveSpeedFactor() const;
	// Seconds since a drag last let go because it was too heavy (prompts: "too heavy to drag")
	float GetTimeSinceDragBreak() const { return m_timeSinceDragBreak; }
	void Release();
	// Releases it with Throw Impulse along the view
	void Throw();
	// Turns the held object by degrees: yaw around the vertical, pitch around the grabber's right axis
	void Rotate(float yawDegrees, float pitchDegrees);
	bool IsHolding() const { return m_joint != nullptr; }
	GameObject* GetHeldObject() const;
	bool IsRotating() const { return m_rotating; }
	float GetHoldDistance() const { return m_holdDistance; }
	void SetHoldDistance(float distance);
	// The point the held body is pulled to: the grabber's position + front * hold distance
	Math::Vector3 GetHoldPoint() const;

	Settings& GetSettings() { return m_settings; }

	// Every grabber that exists (Lua's GetHeldObject asks them)
	static const std::vector<GrabberComponent*>& GetAll() { return s_all; }

private:
	bool GrabBody(GrabbableComponent* grabbable, const float* grabPoint = nullptr);
	// The grabbable the view ray hits first within Reach (and where), null when none
	GameObject* RaycastView(float* hitPoint) const;
	void UpdateJointTarget(float deltaTime = 0.0f);
	void ApplyDrives();
	float ClampHoldDistance(float distance) const;

	Settings m_settings;
	physx::PxD6Joint* m_joint = nullptr;
	physx::PxRigidDynamic* m_body = nullptr;	// the body the joint holds
	GrabbableComponent* m_held = nullptr;
	float m_holdDistance = 1.5f;
	float m_relativeRotation[4] = { 0.0f, 0.0f, 0.0f, 1.0f }; // the body's rotation in the grabber's heading frame (quaternion x y z w)
	float m_farTime = 0.0f;
	// The hold point last frame, for its velocity: the drive is given it so a body carried along doesn't trail behind
	float m_lastHoldPoint[3] = {};
	bool m_hasLastHoldPoint = false;
	float m_holdSpeed = 0.0f;			// m/s the hold point moved last frame
	// Share of the hold point's velocity given to the drive (ApplyDrives): all of it carried bodies along without
	// trailing, but when the hold point stopped they kept going and overshot (heavy bodies have soft springs)
	float m_velocityShare = 0.5f;
	float m_linearW = 1.0f;				// rad/s, the linear drive's natural frequency
	bool m_rotating = false;
	bool m_dragging = false;
	float m_strain = 0.0f;
	float m_strainTime = 0.0f;
	float m_timeSinceDragBreak = 1.0e6f;

	static std::vector<GrabberComponent*> s_all;
};
