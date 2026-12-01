#pragma once
#include "Component.h"
#include "Matrix.h"
#include <memory>
#include <string>
#include <vector>

namespace physx { class PxRigidDynamic; }

class SpectralVehicle; // PhysX EngineDriveVehicle + anti-roll bars, VehicleComponent.cpp

// A wheeled vehicle simulated by PhysX Vehicle (engine, clutch, automatic gearbox, multi wheel differential,
// raycast suspension, tire model). Put it on the vehicle's root object:
//  - meshes under it with physics type "Vehicle" are the body's collision (one convex hull each)
//  - the wheels are objects under it (listed in Wheels, or found by "wheel" in their names), their positions are the
//    wheel centers at rest, the size of their mesh the wheel's radius and width. Wheels don't collide, they ray cast
// The vehicle's forward is the root object's front (+z), up its +y. Driven from Lua with SetInput (or the throttle /
// brake / steer setters). The PhysX actor exists only while playing, Reset puts the vehicle back where it started
class VehicleComponent : public Component
{
public:
	struct Wheel
	{
		std::string Object;		// name of an object under the vehicle
		bool Steer = false;
		bool Drive = true;
		bool Handbrake = false;
	};

	struct Settings
	{
		float Mass = 1500.0f;					// kg, the whole vehicle
		Math::Vector3 CenterOfMassOffset = Math::Vector3(0.0f, 0.0f, 0.0f); // added to the automatic center of mass (wheel center height, middle of the body)
		float PeakTorque = 0.0f;				// engine Nm, 0 = from the mass
		float MaxRPM = 6000.0f;
		float FinalDriveRatio = 4.0f;
		float MaxSteerAngle = 35.0f;			// degrees
		float SuspensionTravel = 0.3f;			// m
		float SuspensionFrequency = 1.6f;		// Hz, natural frequency of the body on its springs: lower is softer
		float SuspensionDamping = 0.5f;			// damping ratio, 1 = no bounce
		float TireGrip = 1.0f;					// friction multiplier
		float BrakeTorque = 0.0f;				// Nm per wheel, 0 = enough to lock the wheels
		float WheelRadius = 0.0f;				// m, 0 = from the wheel meshes
		float WheelWidth = 0.0f;				// m, 0 = from the wheel meshes
		float AntiRoll = 0.6f;					// 0..1 share of the roll the anti-roll bars take out
		// kg m^2 around the vehicle's x (pitch), y (yaw) and z (roll) axes through the center of mass. 0 = a solid box
		// the size of the body. Higher pitches and rolls slower on bumps and in turns
		Math::Vector3 MomentOfInertia = Math::Vector3(0.0f, 0.0f, 0.0f);
	};

	VehicleComponent(GameObject* owner);
	VehicleComponent(GameObject* owner, VehicleComponent* other);
	~VehicleComponent();
	Component::Type GetComponentType() override { return Component::Type::Vehicle; }

	void Start() override;
	void Reset() override;
	void Update(float deltaTime) override;
	void OnActiveChanged(bool active) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
	void DrawBodyHulls();
#endif

	// Called by PhysXManager before every fixed physics step
	void StepVehicle(float deltaTime);
	// Called by PhysXManager after the frame's steps: the root and wheels get the pose between the last two steps
	// (alpha 0 = the previous one), so the vehicle moves smoothly at any frame rate
	void WriteInterpolatedTransforms(float alpha);

	// Arcade input, the usual game controls: accelerate > 0 drives forward (brakes first when rolling backwards),
	// < 0 brakes and then reverses, 0 coasts and holds the vehicle once it is slower than 1 m/s.
	// Steer -1 left .. 1 right, handbrake 0..1 (the wheels marked Handbrake)
	void SetInput(float accelerate, float steer, float handbrake);
	// Direct input, used instead of SetInput until SetInput is called again
	void SetThrottle(float throttle);
	void SetBrake(float brake);
	void SetSteer(float steer);
	void SetHandbrake(float handbrake);
	// -1 reverse, 0 neutral, 1.. a forward gear, or "auto" (any value > 100) for the automatic gearbox
	void SetGear(int gear);

	float GetSpeed() const;			// m/s along the vehicle's front, negative when reversing
	Math::Vector3 GetVelocity() const;
	float GetRPM() const;
	int GetGear() const;			// -1 reverse, 0 neutral, 1.. forward (the gear being shifted into during a shift)
	int GetWheelCount() const { return static_cast<int>(m_wheelObjects.size()); }
	bool IsWheelOnGround(int wheel) const;
	bool IsOnGround() const;		// any wheel touches the ground
	// Moves the vehicle (position and rotation of the matrix) and stops it, e.g. back on its wheels after a roll
	void Teleport(const Math::Matrix& transform);
	void AddImpulse(const Math::Vector3& impulse, const Math::Vector3& position);

	Settings& GetSettings() { return m_settings; }
	// The automatic moment of inertia: a solid box the size of the body (the Vehicle meshes) with the vehicle's mass
	Math::Vector3 ComputeAutoInertia() const;
	// The moment of inertia in use while playing (automatic where the setting is 0), zero in edit mode
	Math::Vector3 GetInertia() const;
	std::vector<Wheel>& GetWheels() { return m_wheels; }
	physx::PxRigidDynamic* GetActor() const;

	// Wheels found by name ("wheel" in an object's name under the vehicle); front ones steer, all drive, rear ones
	// get the handbrake
	void AutoSetupWheels();

private:
	bool CreateVehicle();
	void DestroyVehicle();
	GameObject* FindObject(const std::string& name) const;
	Math::Matrix GetVehicleFrame() const; // owner world without scale
	void ApplyArcadeInput();
	void WriteTransforms(float alpha);

	Settings m_settings;
	std::vector<Wheel> m_wheels;

	std::unique_ptr<SpectralVehicle> m_vehicle;
	std::vector<GameObject*> m_wheelObjects;		// in PhysX wheel id order
	std::vector<Math::Matrix> m_wheelRest;			// each wheel object's rotation + scale relative to the vehicle frame
	std::vector<Math::Matrix> m_wheelInitialLocal;
	Math::Matrix m_initialWorld;
	bool m_started = false;
	class RoadFilter;
	std::unique_ptr<RoadFilter> m_roadFilter;

	// Input
	bool m_arcade = true;
	float m_accelerate = 0.0f;
	float m_steerInput = 0.0f;
	float m_handbrake = 1.0f;		// parked until a script drives it
	float m_throttle = 0.0f;
	float m_brake = 0.0f;
	int m_gear = 1000;				// automatic
};
