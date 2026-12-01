#include "Editor.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "MeshComponent.h"
#include "VehicleComponent.h"
#include "GrabberComponent.h"
#include "GrabbableComponent.h"
#include "ResourceManager.h"
#include "Model.h"
#include "IOManager.h"
#include "iRender.h"
#include "Logger.h"
#include "src/IMGUI/imgui.h"
#include <cmath>
#include <tuple>

// PhysXManager::PhysicsType values (the Editor project has no PhysX headers)
namespace { enum { StaticActor = 0, DynamicActor = 1, VehicleActor = 2, NoCollision = 3 }; }

// "-vehicletest": builds a four wheeled vehicle (cube body with physics type Vehicle, cylinder wheels found by name) on
// flat ground far from the level and drives it: settling on its springs where the wheels were modelled, accelerating
// along its front, steering right, braking into reverse, spinning wheels, teleporting, pushing a loose box, stopping at a
// wall, and the reset when play stops. Closes the editor
void Editor::UpdateVehicleSelfTest(float deltaTime)
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-vehicletest") != IOManager::LaunchArguments.end();
	if (!enabled)
	{
		return;
	}
	static int frame = 0;
	static int failures = 0;
	static int phase = 0;
	static float phaseTime = 0.0f;
	static GameObject* vehicleObject = nullptr;
	static GameObject* box = nullptr;
	static GameObject* wheelFL = nullptr;
	static Math::Matrix initialWorld;
	static Math::Matrix wheelInitialLocal;
	static Math::Vector3 wheelModelled;
	static Math::Vector3 boxStart;
	static Math::Vector3 parkedAt;
	static GameObject* ramp = nullptr;
	static GameObject* pickupObject = nullptr;
	static GameObject* cargo = nullptr;
	static GameObject* grabberObject = nullptr;
	static Math::Vector3 grabFrom, grabFront, pulledFrom;
	static Math::Vector3 pickupStart;
	static float cargoLowest = 1000.0f;
	static float cargoFurthest = -1000.0f;
	static const float rampAngle = 12.0f * 3.14159265f / 180.0f;
	static float lowestSpeed = 1000.0f;
	static float lowestWheelDot = 1.0f;
	static int highestGear = 0;
	static int lastGear = 0, downshifts = 0, neutralFrames = 0;
	static Math::Vector3 lastPosition;
	static float lastRenderedSpeed = -1.0f;
	static std::vector<float> speedChanges;
	static const Math::Vector3 base(6000.0f, 0.0f, 6000.0f);
	frame++;
	auto check = [](bool condition, const std::string& description)
	{
		if (condition) Logger::Warning("VEHICLETEST PASS: {}", description);
		else { failures++; Logger::Error("VEHICLETEST FAIL: {}", description); }
	};
	auto vehicle = [&]() { return vehicleObject ? vehicleObject->GetComponentOfType<VehicleComponent>() : nullptr; };
	auto makeMesh = [](const std::string& name, const std::string& model, const Math::Vector3& position, const Math::Vector3& scale, int physicsType, GameObject* parent)
	{
		GameObject* object = ObjectManager::GetInstance()->CreateObject(name);
		auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(object, Component::Type::Mesh));
		mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>(model));
		mesh->SetPhysicsType(physicsType);
		object->AddComponent(mesh);
		Math::Matrix world = Math::Matrix::MakeScale(scale);
		world.SetPosition(position);
		object->SetWorldMatrix(world);
		if (parent)
		{
			object->SetParent(parent);
		}
		return object;
	};
	// Simulated time: physics clamps every frame to 0.1 s
	// The game's own frame time (physics clamps each frame to 0.1 s)
	const float dt = std::min(deltaTime, 0.1f);
	if (IsStarted())
	{
		phaseTime += dt;
	}
	auto next = [&]() { phase++; phaseTime = 0.0f; };

	if (frame == 20)
	{
		makeMesh("VehicleTest Ground", "Default Cube", base + Math::Vector3(0.0f, -1.0f, 0.0f), Math::Vector3(150.0f, 1.0f, 150.0f), StaticActor, nullptr);
		makeMesh("VehicleTest Wall", "Default Cube", base + Math::Vector3(-40.0f, 1.5f, 0.0f), Math::Vector3(4.0f, 1.5f, 0.3f), StaticActor, nullptr);
		box = makeMesh("VehicleTest Box", "Default Cube", base + Math::Vector3(40.0f, 0.5f, 0.0f), Math::Vector3(0.5f, 0.5f, 0.5f), DynamicActor, nullptr);
		box->GetComponentOfType<MeshComponent>()->SetMass(100.0f);
		// A 12 degree slope going down towards +z
		ramp = makeMesh("VehicleTest Ramp", "Default Cube", base, Math::Vector3(6.0f, 0.5f, 20.0f), StaticActor, nullptr);
		Math::Matrix rampWorld = Math::Matrix::MakeScale(Math::Vector3(6.0f, 0.5f, 20.0f)) * Math::Matrix::MakeRotationX(rampAngle);
		rampWorld.SetPosition(base + Math::Vector3(0.0f, 4.5f, 80.0f));
		ramp->SetWorldMatrix(rampWorld);

		// A jeep sized vehicle: root at the ground below the body, wheels 0.35 m in radius
		vehicleObject = ObjectManager::GetInstance()->CreateObject("VehicleTest Jeep");
		vehicleObject->SetPosition(base);
		auto component = std::static_pointer_cast<VehicleComponent>(ComponentFactory::CreateComponent(vehicleObject, Component::Type::Vehicle));
		vehicleObject->AddComponent(component);
		makeMesh("Body", "Default Cube", base + Math::Vector3(0.0f, 0.85f, 0.0f), Math::Vector3(0.9f, 0.35f, 2.0f), VehicleActor, vehicleObject);
		const float x = 0.85f, z = 1.35f, r = 0.35f;
		wheelFL = makeMesh("WheelFL", "Default Cylinder", base + Math::Vector3(x, r, z), Math::Vector3(0.12f, r, r), NoCollision, vehicleObject);
		makeMesh("WheelFR", "Default Cylinder", base + Math::Vector3(-x, r, z), Math::Vector3(0.12f, r, r), NoCollision, vehicleObject);
		makeMesh("WheelRL", "Default Cylinder", base + Math::Vector3(x, r, -z), Math::Vector3(0.12f, r, r), NoCollision, vehicleObject);
		makeMesh("WheelRR", "Default Cylinder", base + Math::Vector3(-x, r, -z), Math::Vector3(0.12f, r, r), NoCollision, vehicleObject);
		component->AutoSetupWheels();
		// Roll inertia set by hand, the other two automatic
		component->GetSettings().MomentOfInertia = Math::Vector3(0.0f, 0.0f, 900.0f);
		int steering = 0, handbrake = 0;
		for (const auto& wheel : component->GetWheels())
		{
			steering += wheel.Steer ? 1 : 0;
			handbrake += wheel.Handbrake ? 1 : 0;
		}
		check(component->GetWheels().size() == 4 && steering == 2 && handbrake == 2, "Find Wheels lists four wheels, the front two steer, the rear two get the handbrake");
		initialWorld = vehicleObject->GetWorldMatrix();

		// A pickup whose body doesn't collide: hidden boxes (Visible off, physics type Vehicle) make a cab and an open
		// bed, with a loose 20 kg crate in the bed
		{
			const Math::Vector3 at = base + Math::Vector3(-40.0f, 0.0f, -60.0f);
			pickupObject = ObjectManager::GetInstance()->CreateObject("VehicleTest Pickup");
			pickupObject->SetPosition(at);
			auto pickup = std::static_pointer_cast<VehicleComponent>(ComponentFactory::CreateComponent(pickupObject, Component::Type::Vehicle));
			pickupObject->AddComponent(pickup);
			makeMesh("Body", "Default Cube", at + Math::Vector3(0.0f, 0.9f, 0.0f), Math::Vector3(0.9f, 0.4f, 2.2f), NoCollision, pickupObject);
			auto hidden = [&](const std::string& name, const Math::Vector3& low, const Math::Vector3& high)
			{
				GameObject* box = makeMesh(name, "Default Cube", at + (low + high) * 0.5f, (high - low) * 0.5f, VehicleActor, pickupObject);
				box->GetComponentOfType<MeshComponent>()->SetVisible(false);
			};
			hidden("Cab", Math::Vector3(-0.9f, 0.5f, 0.2f), Math::Vector3(0.9f, 1.9f, 2.2f));
			hidden("BedFloor", Math::Vector3(-0.9f, 0.45f, -2.2f), Math::Vector3(0.9f, 0.75f, 0.2f));
			hidden("BedLeft", Math::Vector3(-0.9f, 0.75f, -2.2f), Math::Vector3(-0.8f, 1.3f, 0.2f));
			hidden("BedRight", Math::Vector3(0.8f, 0.75f, -2.2f), Math::Vector3(0.9f, 1.3f, 0.2f));
			hidden("Tailgate", Math::Vector3(-0.8f, 0.75f, -2.2f), Math::Vector3(0.8f, 1.3f, -2.1f));
			const float r = 0.38f;
			for (const auto& [name, x, z] : { std::tuple<const char*, float, float>{ "WheelFL", -0.95f, 1.5f }, { "WheelFR", 0.95f, 1.5f }, { "WheelRL", -0.95f, -1.5f }, { "WheelRR", 0.95f, -1.5f } })
			{
				makeMesh(name, "Default Cylinder", at + Math::Vector3(x, r, z), Math::Vector3(0.13f, r, r), NoCollision, pickupObject);
			}
			pickup->AutoSetupWheels();
			pickup->GetSettings().Mass = 1800.0f;
			cargo = makeMesh("Crate", "Default Cube", at + Math::Vector3(0.0f, 1.05f, -1.0f), Math::Vector3(0.3f, 0.3f, 0.3f), DynamicActor, nullptr);
			cargo->GetComponentOfType<MeshComponent>()->SetMass(20.0f);
		}
		wheelInitialLocal = wheelFL->GetLocalMatrix();
		wheelModelled = wheelFL->GetWorldMatrix().GetPosition();
		m_gameFullscreen = false;
	}
	else if (frame == 30)
	{
		StartSimulation();
		phase = 1;
		phaseTime = 0.0f;
	}
	if (frame <= 30 || !vehicle())
	{
		return;
	}
	auto v = vehicle();

	if (phase == 1 && phaseTime > 2.5f)
	{
		check(v->GetActor() != nullptr && v->GetWheelCount() == 4, "the vehicle has a PhysX actor and four wheels while playing");
		{
			const Math::Vector3 used = v->GetInertia();
			const Math::Vector3 automatic = v->ComputeAutoInertia();
			check(std::fabs(used.z - 900.0f) < 0.5f && std::fabs(used.x - automatic.x) < 1.0f && std::fabs(used.y - automatic.y) < 1.0f,
				"the moment of inertia set on one axis is used, the others are automatic (" + std::to_string(used.x) + ", " + std::to_string(used.y) + ", " + std::to_string(used.z) + ")");
		}
		check(v->IsWheelOnGround(0) && v->IsWheelOnGround(1) && v->IsWheelOnGround(2) && v->IsWheelOnGround(3), "all four wheels stand on the ground");
		check(std::fabs(v->GetSpeed()) < 0.3f, "parked, it stays where it is (" + std::to_string(v->GetSpeed()) + " m/s)");
		const float drop = wheelFL->GetWorldMatrix().GetPosition().y - wheelModelled.y;
		check(std::fabs(drop) < 0.06f, "at rest the wheels are where they were modelled (" + std::to_string(drop) + " m)");
		v->SetInput(1.0f, 0.0f, 0.0f);
		next();
	}
	else if (phase == 2 && phaseTime <= 4.0f)
	{
		// The wheel's up axis relative to the vehicle swings around while it rolls
		const Math::Matrix relative = wheelFL->GetWorldMatrix() * vehicleObject->GetWorldMatrix().GetInverse();
		Math::Vector3 up = relative.GetUp();
		Math::Vector3 restUp = wheelInitialLocal.GetUp();
		up = up * (1.0f / std::max(up.Length(), 1e-6f));
		restUp = restUp * (1.0f / std::max(restUp.Length(), 1e-6f));
		lowestWheelDot = std::min(lowestWheelDot, up.Dot(restUp));
		highestGear = std::max(highestGear, v->GetGear());
		// Full throttle: the gear only goes up, and a shift shows the gear it goes into, never neutral
		const int gear = v->GetGear();
		if (phaseTime > 0.3f)
		{
			downshifts += gear < lastGear ? 1 : 0;
			neutralFrames += gear == 0 ? 1 : 0;
		}
		lastGear = gear;
		// Smoothness: the drawn speed (movement this frame / frame time) changes little from frame to frame. Drawn at
		// the last physics step it jumped with the number of 120 Hz steps that fit into each frame: 27% at the 95th
		// percentile in a Debug build, ~6-7% interpolated (the rest is the real acceleration and shifts)
		const Math::Vector3 position = vehicleObject->GetWorldMatrix().GetPosition();
		if (dt > 0.0f && phaseTime > dt * 1.5f)
		{
			const float renderedSpeed = (position - lastPosition).Length() / dt;
			if (lastRenderedSpeed > 3.0f)
			{
				speedChanges.push_back(std::fabs(renderedSpeed - lastRenderedSpeed) / lastRenderedSpeed);
			}
			lastRenderedSpeed = renderedSpeed;
		}
		lastPosition = position;
	}
	else if (phase == 2 && phaseTime > 4.0f)
	{
		const Math::Vector3 moved = vehicleObject->GetWorldMatrix().GetPosition() - initialWorld.GetPosition();
		check(v->GetSpeed() > 8.0f, "full throttle for 4 s reaches " + std::to_string(v->GetSpeed() * 3.6f) + " km/h");
		check(moved.z > 10.0f && std::fabs(moved.x) < 1.5f, "it drives along its front (+z " + std::to_string(moved.z) + " m, x " + std::to_string(moved.x) + " m)");
		// A shift passes through neutral for the switch time, so the highest gear reached is checked
		check(highestGear >= 2, "the automatic gearbox shifted up (up to gear " + std::to_string(highestGear) + ")");
		check(downshifts == 0 && neutralFrames == 0, "at full throttle the gears only go up and never show neutral (" + std::to_string(downshifts) + " downshifts, " + std::to_string(neutralFrames) + " frames in N)");
		std::sort(speedChanges.begin(), speedChanges.end());
		const float p95 = speedChanges.empty() ? 1.0f : speedChanges[speedChanges.size() * 95 / 100];
		check(speedChanges.size() > 10 && p95 < 0.12f, "the vehicle moves smoothly between physics steps (95% of frames change the drawn speed by under " + std::to_string(p95 * 100.0f) + "%, " + std::to_string(speedChanges.size()) + " frames)");
		check(lowestWheelDot < 0.0f, "the wheel objects turn with the wheels (lowest up axis dot " + std::to_string(lowestWheelDot) + ")");
		check(v->GetRPM() > 500.0f, "the engine runs (" + std::to_string(v->GetRPM()) + " rpm)");
		v->SetInput(0.5f, 1.0f, 0.0f);
		next();
	}
	else if (phase == 3 && phaseTime > 1.5f)
	{
		const Math::Vector3 front = vehicleObject->GetWorldMatrix().GetFront();
		// The engine is left-handed: facing +z, +x is right (GetLeft is -x), a right turn swings the front towards +x
		check(front.x > 0.15f, "steering right turns right (front " + std::to_string(front.x) + ", " + std::to_string(front.z) + ")");
		v->SetInput(-1.0f, 0.0f, 0.0f);
		lowestSpeed = 1000.0f;
		next();
	}
	else if (phase == 4)
	{
		lowestSpeed = std::min(lowestSpeed, std::fabs(v->GetSpeed()));
		if (phaseTime > 7.0f)
		{
			check(lowestSpeed < 1.0f, "pulling back brakes the vehicle to a stop");
			check(v->GetSpeed() < -1.0f && v->GetGear() == -1, "holding it goes on into reverse (" + std::to_string(v->GetSpeed()) + " m/s, gear " + std::to_string(v->GetGear()) + ")");
			// Behind the loose box, facing it
			v->Teleport(Math::Matrix::MakeTranslation(base + Math::Vector3(40.0f, 0.3f, -14.0f)));
			v->SetInput(0.0f, 0.0f, 1.0f);
			next();
		}
	}
	else if (phase == 5 && phaseTime > 1.0f)
	{
		const Math::Vector3 position = vehicleObject->GetWorldMatrix().GetPosition();
		check(std::fabs(position.x - (base.x + 40.0f)) < 0.2f && std::fabs(position.z - (base.z - 14.0f)) < 0.3f && std::fabs(v->GetSpeed()) < 0.5f, "Teleport moves and stops the vehicle");
		boxStart = box->GetWorldMatrix().GetPosition();
		v->SetInput(1.0f, 0.0f, 0.0f);
		next();
	}
	else if (phase == 6 && phaseTime > 4.0f)
	{
		const float pushed = (box->GetWorldMatrix().GetPosition() - boxStart).Length();
		check(pushed > 2.0f, "the body hits and pushes a loose 100 kg box (" + std::to_string(pushed) + " m)");
		// In front of the wall
		v->Teleport(Math::Matrix::MakeTranslation(base + Math::Vector3(-40.0f, 0.3f, -14.0f)));
		v->SetInput(0.0f, 0.0f, 1.0f);
		next();
	}
	else if (phase == 7 && phaseTime > 1.0f)
	{
		v->SetInput(1.0f, 0.0f, 0.0f);
		next();
	}
	else if (phase == 8 && phaseTime > 4.0f)
	{
		const Math::Vector3 position = vehicleObject->GetWorldMatrix().GetPosition();
		check(position.z < base.z - 1.0f, "a static wall stops it (front of the vehicle at z " + std::to_string(position.z + 2.0f - base.z) + ", wall at 0)");
		// Parked on the ramp, nose downhill
		Math::Matrix onRamp = Math::Matrix::MakeRotationX(rampAngle);
		onRamp.SetPosition(ramp->GetWorldMatrix().GetPosition() + onRamp.GetUp() * 0.6f);
		v->Teleport(onRamp);
		v->SetInput(0.0f, 0.0f, 1.0f);
		next();
	}
	else if (phase == 9 && phaseTime > 1.5f)
	{
		parkedAt = vehicleObject->GetWorldMatrix().GetPosition();
		next();
	}
	else if (phase == 10 && phaseTime > 3.0f)
	{
		const float drift = (vehicleObject->GetWorldMatrix().GetPosition() - parkedAt).Length();
		check(drift < 0.05f, "parked on a 12 degree slope it doesn't creep (" + std::to_string(drift) + " m in 3 s, " + std::to_string(v->GetSpeed()) + " m/s)");
		v->SetInput(0.0f, 0.0f, 0.0f);
		next();
	}
	else if (phase == 11 && phaseTime > 3.0f)
	{
		const float drift = (vehicleObject->GetWorldMatrix().GetPosition() - parkedAt).Length();
		check(drift < 0.1f, "a driver without input holds it on the slope too (" + std::to_string(drift) + " m)");
		// The pickup drives off with the crate in its bed
		pickupStart = pickupObject->GetWorldMatrix().GetPosition();
		const Math::Matrix bed = pickupObject->GetWorldMatrix().GetInverse();
		const Math::Vector3 crate = cargo->GetWorldMatrix().GetPosition().Transform(bed);
		check(crate.y > 0.95f && crate.y < 1.2f && std::fabs(crate.z + 1.0f) < 0.2f, "the crate rests on the bed floor of hidden boxes, not on a hull around the body (local y " + std::to_string(crate.y) + ")");
		pickupObject->GetComponentOfType<VehicleComponent>()->SetInput(0.5f, 0.0f, 0.0f);
		cargoLowest = 1000.0f;
		next();
	}
	else if (phase == 12)
	{
		const Math::Vector3 crate = cargo->GetWorldMatrix().GetPosition().Transform(pickupObject->GetWorldMatrix().GetInverse());
		cargoLowest = std::min(cargoLowest, crate.y);
		if (phaseTime > 4.0f)
		{
			pickupObject->GetComponentOfType<VehicleComponent>()->SetInput(-1.0f, 0.0f, 0.0f);
			next();
		}
	}
	else if (phase == 13)
	{
		const Math::Vector3 crate = cargo->GetWorldMatrix().GetPosition().Transform(pickupObject->GetWorldMatrix().GetInverse());
		cargoLowest = std::min(cargoLowest, crate.y);
		auto pickup = pickupObject->GetComponentOfType<VehicleComponent>();
		// Pressed against the cab while braking: the drawn crate must not be drawn inside it. Its pose was a frame behind
		// the vehicle's (read before the physics steps) and showed it 0.2-0.4 m into the cab
		cargoFurthest = std::max(cargoFurthest, crate.z);
		// Brakes until it is slow, then lets go (holding back would reverse)
		if (std::fabs(pickup->GetSpeed()) < 1.0f)
		{
			pickup->SetInput(0.0f, 0.0f, 0.0f);
		}
		if (phaseTime > 3.0f)
		{
			const float travelled = (pickupObject->GetWorldMatrix().GetPosition() - pickupStart).Length();
			const bool inBed = std::fabs(crate.x) < 0.8f && crate.z > -2.1f && crate.z < 0.2f && crate.y > 0.9f && crate.y < 1.6f;
			check(travelled > 5.0f && inBed && cargoLowest > 0.9f, "the crate rides along in the bed and stays in it when the pickup brakes (" + std::to_string(travelled) +
				" m driven, crate at " + std::to_string(crate.x) + ", " + std::to_string(crate.y) + ", " + std::to_string(crate.z) + ")");
			check(std::fabs(pickup->GetSpeed()) < 1.5f, "the pickup stopped");
			check(cargoFurthest < -0.05f, "the crate is drawn against the cab, not inside it (furthest local z " + std::to_string(cargoFurthest) + ", the cab face is at -0.1 for its center)");
			next();
		}
	}
	else if (phase == 14 && phaseTime > 2.0f)
	{
		// A grabbable vehicle (a cart): the 1800 kg pickup is too heavy to lift, so a grabber behind it drags it by the
		// tailgate. Held, it rolls freely
		auto grabbable = ComponentFactory::CreateComponent(pickupObject, Component::Type::Grabbable);
		pickupObject->AddComponent(grabbable);
		grabberObject = ObjectManager::GetInstance()->CreateObject("VehicleTest Grabber");
		auto grabber = std::static_pointer_cast<GrabberComponent>(ComponentFactory::CreateComponent(grabberObject, Component::Type::Grabber));
		grabber->GetSettings().BuiltInControls = false;
		grabberObject->AddComponent(grabber);
		const Math::Matrix& world = pickupObject->GetWorldMatrix();
		Math::Vector3 front = world.GetFront();
		front.y = 0.0f;
		front.Normalize();
		const Math::Vector3 tailgate = world.GetPosition() - front * 2.2f + Math::Vector3(0.0f, 1.0f, 0.0f);
		grabFrom = tailgate - front * 1.6f + Math::Vector3(0.0f, 0.3f, 0.0f);
		grabFront = (tailgate - grabFrom).GetNormal();
		Math::Matrix view;
		const Math::Vector3 right = Math::Vector3(0.0f, 1.0f, 0.0f).Cross(grabFront).GetNormal();
		const Math::Vector3 up = grabFront.Cross(right);
		const Math::Vector3 rows[4] = { right, up, grabFront, grabFrom };
		for (int r = 0; r < 4; r++)
		{
			view.data[r][0] = rows[r].x; view.data[r][1] = rows[r].y; view.data[r][2] = rows[r].z; view.data[r][3] = r == 3 ? 1.0f : 0.0f;
		}
		grabberObject->SetWorldMatrix(view);
		check(grabbable->Is<GrabbableComponent>()->GetBody() != nullptr, "a Grabbable on a vehicle finds the vehicle's body");
		check(grabber->GetAimedObject() == pickupObject && !grabber->CanGrab(pickupObject) && grabber->CanDrag(pickupObject), "aimed at, the 1800 kg vehicle can be dragged, not lifted");
		check(grabber->Grab() && grabber->IsDragging(), "grabbing the tailgate starts a drag");
		pulledFrom = pickupObject->GetWorldMatrix().GetPosition();
		next();
	}
	else if (phase == 15)
	{
		// Walking backwards at 0.8 m/s for 4 s: it rolls after the grabber
		Math::Matrix view = grabberObject->GetWorldMatrix();
		view.SetPosition(grabFrom - grabFront * (0.8f * std::min(phaseTime, 4.0f)));
		grabberObject->SetWorldMatrix(view);
		auto grabber = grabberObject->GetComponentOfType<GrabberComponent>();
		if (phaseTime > 4.5f)
		{
			const float moved = (pickupObject->GetWorldMatrix().GetPosition() - pulledFrom).Length();
			check(grabber->IsDragging() && moved > 2.0f, "held, the vehicle rolls after the grabber (" + std::to_string(moved) + " m, strain " + std::to_string(grabber->GetStrain()) + ")");
			grabber->Release();
			next();
		}
	}
	else if (phase == 16 && phaseTime > 2.0f)
	{
		auto pickup = pickupObject->GetComponentOfType<VehicleComponent>();
		check(std::fabs(pickup->GetSpeed()) < 0.3f, "let go, its brakes hold it again (" + std::to_string(pickup->GetSpeed()) + " m/s)");
		StopSimulation();
		next();
	}
	else if (phase == 17)
	{
		static int wait = 0;
		if (++wait == 10)
		{
			const float offset = (vehicleObject->GetWorldMatrix().GetPosition() - initialWorld.GetPosition()).Length();
			const float wheelOffset = (wheelFL->GetLocalMatrix().GetPosition() - wheelInitialLocal.GetPosition()).Length();
			check(offset < 0.001f && wheelOffset < 0.001f, "stopping the game puts the vehicle and its wheels back");
			check(v->GetActor() == nullptr, "the PhysX actor is gone in edit mode");
			Logger::Warning(failures == 0 ? "VEHICLETEST RESULT: ALL PASSED" : "VEHICLETEST RESULT: {} FAILED", failures);
			PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
		}
	}
	if (frame > 30 && phase < 17 && phaseTime > 30.0f)
	{
		check(false, "phase " + std::to_string(phase) + " timed out");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
}
