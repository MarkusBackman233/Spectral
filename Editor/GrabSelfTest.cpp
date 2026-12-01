#include "Editor.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "MeshComponent.h"
#include "GrabbableComponent.h"
#include "GrabberComponent.h"
#include "CompoundBodyComponent.h"
#include "ResourceManager.h"
#include "Model.h"
#include "IOManager.h"
#include "iRender.h"
#include "Logger.h"
#include "iPhysics.h"
#include <cmath>

// PhysXManager::PhysicsType values (the Editor project has no PhysX headers)
namespace { enum { StaticActor = 0, DynamicActor = 1 }; }

// "-grabtest": a camera object with a Grabber Component and grabbable boxes of 10, 40 and 500 kg, far from the level.
// Picks the 10 kg crate up and checks that it follows the hold point when the camera turns, moves nearer / further with
// the hold distance (the scroll wheel's job), turns with Rotate, drops and is thrown; that the 40 kg box follows slower
// and is thrown slower (mass against the grabber's Max Force / Throw Impulse), the 500 kg one is dragged instead, a box
// held into a wall is let go, objects without a Grabbable can't be picked up, and the reset when play stops. Closes the
// editor
void Editor::UpdateGrabSelfTest(float deltaTime)
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-grabtest") != IOManager::LaunchArguments.end();
	if (!enabled)
	{
		return;
	}
	static int frame = 0;
	static int failures = 0;
	static int phase = 0;
	static float phaseTime = 0.0f;
	static GameObject* camera = nullptr;
	static GameObject* crate = nullptr;
	static GameObject* medium = nullptr;
	static GameObject* heavy = nullptr;
	static GameObject* plain = nullptr;
	static GameObject* basket = nullptr;
	static GameObject* basketWall = nullptr;
	static GameObject* pebble = nullptr;
	static Math::Vector3 throwStart;
	static Math::Vector3 frontBefore;
	static float lightCatchUp = -1.0f, mediumCatchUp = -1.0f;
	static float lightThrow = 0.0f;
	static float walkLag = 0.0f;
	static float walkOvershoot = 0.0f;
	static const Math::Vector3 base(-6000.0f, 0.0f, 6000.0f);
	static const Math::Vector3 basketStart = base + Math::Vector3(-1.5f, 0.0f, 3.5f);
	static const Math::Vector3 eye = base + Math::Vector3(0.0f, 1.6f, 0.0f);
	static const Math::Vector3 crateStart = base + Math::Vector3(0.0f, 0.25f, 2.0f);
	frame++;
	auto check = [](bool condition, const std::string& description)
	{
		if (condition) Logger::Warning("GRABTEST PASS: {}", description);
		else { failures++; Logger::Error("GRABTEST FAIL: {}", description); }
	};
	auto makeMesh = [](const std::string& name, const Math::Vector3& position, const Math::Vector3& scale, int physicsType, float mass, bool grabbable)
	{
		GameObject* object = ObjectManager::GetInstance()->CreateObject(name);
		auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(object, Component::Type::Mesh));
		mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
		mesh->SetPhysicsType(physicsType);
		mesh->SetMass(mass);
		object->AddComponent(mesh);
		if (grabbable)
		{
			object->AddComponent(ComponentFactory::CreateComponent(object, Component::Type::Grabbable));
		}
		Math::Matrix world = Math::Matrix::MakeScale(scale);
		world.SetPosition(position);
		object->SetWorldMatrix(world);
		return object;
	};
	auto unit = [](Math::Vector3 v) { return v.Normalize(); };
	// The camera object looking from a point at a target, rows: right, up, front, position
	auto look = [&](const Math::Vector3& from, const Math::Vector3& target)
	{
		Math::Vector3 front = target - from;
		front.Normalize();
		Math::Vector3 right = Math::Vector3(0.0f, 1.0f, 0.0f).Cross(front);
		right.Normalize();
		const Math::Vector3 up = front.Cross(right);
		Math::Matrix world;
		const Math::Vector3 rows[4] = { right, up, front, from };
		for (int r = 0; r < 4; r++)
		{
			world.data[r][0] = rows[r].x; world.data[r][1] = rows[r].y; world.data[r][2] = rows[r].z; world.data[r][3] = r == 3 ? 1.0f : 0.0f;
		}
		camera->SetWorldMatrix(world);
	};
	auto place = [](GameObject* object, const Math::Vector3& position)
	{
		Math::Matrix world = Math::Matrix::MakeScale(object->GetWorldMatrix().GetScale());
		world.SetPosition(position);
		object->SetWorldMatrix(world);
		object->SyncPhysicsActors();
	};
	auto grabber = [&]() { return camera ? camera->GetGrabberComponent() : nullptr; };
	auto positionOf = [](GameObject* object) { return object->GetWorldMatrix().GetPosition(); };
	const float dt = std::min(deltaTime, 0.1f);
	if (IsStarted())
	{
		phaseTime += dt;
	}
	auto next = [&]() { phase++; phaseTime = 0.0f; };

	if (frame == 20)
	{
		makeMesh("GrabTest Ground", base + Math::Vector3(0.0f, -1.0f, 0.0f), Math::Vector3(40.0f, 1.0f, 40.0f), StaticActor, 1.0f, false);
		// A wall to the right of the camera, 1 m away
		makeMesh("GrabTest Wall", base + Math::Vector3(1.2f, 2.0f, 0.0f), Math::Vector3(0.2f, 2.0f, 3.0f), StaticActor, 1.0f, false);
		crate = makeMesh("GrabTest Crate", crateStart, Math::Vector3(0.25f, 0.25f, 0.25f), DynamicActor, 10.0f, true);
		medium = makeMesh("GrabTest Medium", base + Math::Vector3(-1.5f, 0.25f, 2.0f), Math::Vector3(0.25f, 0.25f, 0.25f), DynamicActor, 40.0f, true);
		heavy = makeMesh("GrabTest Heavy", base + Math::Vector3(-3.0f, 0.5f, 2.0f), Math::Vector3(0.5f, 0.5f, 0.5f), DynamicActor, 500.0f, true);
		plain = makeMesh("GrabTest Plain", base + Math::Vector3(3.0f, 0.25f, 4.0f), Math::Vector3(0.25f, 0.25f, 0.25f), DynamicActor, 10.0f, false);
		// A basket of five cubes (2 kg each, plain Static meshes) under a root with a Compound Body and a Grabbable, a
		// 1 kg pebble in it
		basket = ObjectManager::GetInstance()->CreateObject("GrabTest Basket");
		basket->SetPosition(basketStart);
		basket->AddComponent(ComponentFactory::CreateComponent(basket, Component::Type::CompoundBody));
		basket->AddComponent(ComponentFactory::CreateComponent(basket, Component::Type::Grabbable));
		auto part = [&](const std::string& name, const Math::Vector3& offset, const Math::Vector3& scale)
		{
			GameObject* object = makeMesh(name, basketStart + offset, scale, StaticActor, 2.0f, false);
			object->SetParent(basket);
			return object;
		};
		part("Bottom", Math::Vector3(0.0f, 0.04f, 0.0f), Math::Vector3(0.35f, 0.04f, 0.35f));
		basketWall = part("WallLeft", Math::Vector3(-0.33f, 0.25f, 0.0f), Math::Vector3(0.02f, 0.2f, 0.35f));
		part("WallRight", Math::Vector3(0.33f, 0.25f, 0.0f), Math::Vector3(0.02f, 0.2f, 0.35f));
		part("WallFront", Math::Vector3(0.0f, 0.25f, 0.33f), Math::Vector3(0.31f, 0.2f, 0.02f));
		part("WallBack", Math::Vector3(0.0f, 0.25f, -0.33f), Math::Vector3(0.31f, 0.2f, 0.02f));
		pebble = makeMesh("GrabTest Pebble", basketStart + Math::Vector3(0.0f, 0.25f, 0.0f), Math::Vector3(0.08f, 0.08f, 0.08f), DynamicActor, 1.0f, false);
		// The grabber on the camera object; the scene's own cameras are switched off (never saved) so it is the view
		for (const auto& weak : ObjectManager::GetInstance()->GetComponentsOfType(Component::Type::Camera))
		{
			if (auto component = weak.lock()) component->GetOwner()->SetEnabled(false);
		}
		camera = ObjectManager::GetInstance()->CreateObject("GrabTest Camera");
		camera->AddComponent(ComponentFactory::CreateComponent(camera, Component::Type::Camera));
		auto component = std::static_pointer_cast<GrabberComponent>(ComponentFactory::CreateComponent(camera, Component::Type::Grabber));
		component->GetSettings().BuiltInControls = false; // no keyboard in the test, the calls below do what the keys do
		camera->AddComponent(component);
		look(eye, crateStart);
		m_gameFullscreen = false;
	}
	else if (frame == 30)
	{
		StartSimulation();
		phase = 1;
		phaseTime = 0.0f;
	}
	if (frame <= 30 || !grabber())
	{
		return;
	}
	auto g = grabber();
	auto crateGrab = crate->GetGrabbableComponent();

	if (phase == 1 && phaseTime > 1.0f)
	{
		check(g->GetAimedObject() == crate, "the crate under the crosshair is the aimed object");
		{
			// RaycastStatic (the vehicle chase camera's) goes through the loose crate to the ground behind it
			Math::Vector3 toCrate = crateStart - eye;
			toCrate.Normalize();
			const Physics::RaycastHit all = Physics::Raycast(eye, toCrate, 10.0f);
			const Physics::RaycastHit onlyStatic = Physics::RaycastStatic(eye, toCrate, 10.0f);
			check(all.hasHit && all.gameObject == crate && onlyStatic.hasHit && onlyStatic.gameObject != crate && onlyStatic.distance > all.distance,
				"RaycastStatic ignores the dynamic crate and hits the ground behind it (" + std::to_string(onlyStatic.distance) + " m, Raycast " + std::to_string(all.distance) + " m)");
		}
		check(g->Grab() && g->IsHolding() && g->GetHeldObject() == crate && crateGrab->IsHeld() && crateGrab->GetHolder() == g, "the crate is picked up");
		check(!g->CanGrab(heavy) && g->CanDrag(heavy) && g->Grab(heavy) && g->IsDragging() && g->GetHeldObject() == heavy, "a 500 kg body over Max Mass isn't lifted, it is dragged");
		check(g->Grab(crate) && !g->IsDragging() && g->GetHeldObject() == crate, "the crate is lifted again");
		check(!g->Grab(plain) && g->GetHeldObject() == crate, "an object without a Grabbable Component can't be picked up");
		// Look ahead and up: the crate has to come off the ground and follow
		look(eye, eye + Math::Vector3(-0.5f, 0.4f, 1.0f));
		next();
	}
	else if (phase == 2 && phaseTime > 1.5f)
	{
		Math::Vector3 view = Math::Vector3(-0.5f, 0.4f, 1.0f);
		view.Normalize();
		const Math::Vector3 expected = eye + view * g->GetHoldDistance();
		const float offBy = (positionOf(crate) - expected).Length();
		check((g->GetHoldPoint() - expected).Length() < 0.001f, "GetHoldPoint is the grabber's position + front * hold distance");
		check(offBy < 0.08f, "the crate follows the hold point when the camera turns (" + std::to_string(offBy) + " m off)");
		g->SetHoldDistance(100.0f);
		next();
	}
	else if (phase == 3 && phaseTime > 1.5f)
	{
		const float distance = (positionOf(crate) - eye).Length();
		check(std::fabs(g->GetHoldDistance() - g->GetSettings().MaxHoldDistance) < 0.001f && std::fabs(distance - g->GetSettings().MaxHoldDistance) < 0.1f,
			"a hold distance past the range moves it to the far end (" + std::to_string(distance) + " m from the camera)");
		g->SetHoldDistance(0.0f);
		next();
	}
	else if (phase == 4 && phaseTime > 1.5f)
	{
		const float distance = (positionOf(crate) - eye).Length();
		check(std::fabs(distance - g->GetSettings().MinHoldDistance) < 0.1f, "and nearer to the near end (" + std::to_string(distance) + " m)");
		frontBefore = unit(crate->GetWorldMatrix().GetFront());
		g->Rotate(90.0f, 0.0f);
		next();
	}
	else if (phase == 5 && phaseTime > 1.5f)
	{
		const Math::Vector3 front = unit(crate->GetWorldMatrix().GetFront());
		const float dot = front.Dot(frontBefore);
		check(std::fabs(dot) < 0.1f && std::fabs(front.y) < 0.1f, "Rotate(90, 0) turns it a quarter around the vertical (front . old front " + std::to_string(dot) + ")");
		g->Rotate(0.0f, 90.0f);
		next();
	}
	else if (phase == 6 && phaseTime > 1.5f)
	{
		const Math::Vector3 up = unit(crate->GetWorldMatrix().GetUp());
		check(std::fabs(up.y) < 0.1f, "Rotate(0, 90) tips it onto its side (up.y " + std::to_string(up.y) + ")");
		g->Release();
		check(!g->IsHolding() && !crateGrab->IsHeld(), "Release lets go");
		next();
	}
	else if (phase == 7 && phaseTime > 2.0f)
	{
		check(positionOf(crate).y < base.y + 0.4f, "the dropped crate falls to the ground (y " + std::to_string(positionOf(crate).y - base.y) + ")");
		// Mass: the same lift for the 10 kg crate and the 40 kg box, timed until each is within 0.1 m of the hold point
		place(crate, base + Math::Vector3(0.0f, 0.25f, 1.5f));
		look(eye, base + Math::Vector3(0.0f, 0.25f, 1.5f));
		next();
	}
	else if (phase == 8 && phaseTime > 0.5f)
	{
		if (!g->IsHolding())
		{
			check(g->Grab(), "the crate is picked up off the ground for the lift");
			look(eye, eye + Math::Vector3(0.0f, 0.6f, 1.0f));
		}
		else if (lightCatchUp < 0.0f && (positionOf(crate) - g->GetHoldPoint()).Length() < 0.1f)
		{
			lightCatchUp = phaseTime - 0.5f;
		}
		if (phaseTime > 3.0f)
		{
			throwStart = positionOf(crate);
			g->Throw();
			next();
		}
	}
	else if (phase == 9 && phaseTime > 0.25f)
	{
		lightThrow = (positionOf(crate) - throwStart).Length();
		check(!g->IsHolding() && lightThrow > 1.5f, "Throw sends the crate flying along the view (" + std::to_string(lightThrow) + " m in 0.25 s)");
		place(medium, base + Math::Vector3(0.0f, 0.25f, 1.5f));
		look(eye, base + Math::Vector3(0.0f, 0.25f, 1.5f));
		next();
	}
	else if (phase == 10 && phaseTime > 0.5f)
	{
		if (!g->IsHolding())
		{
			check(g->Grab(), "the 40 kg box is picked up");
			look(eye, eye + Math::Vector3(0.0f, 0.6f, 1.0f));
		}
		else if (mediumCatchUp < 0.0f && (positionOf(medium) - g->GetHoldPoint()).Length() < 0.1f)
		{
			mediumCatchUp = phaseTime - 0.5f;
		}
		if (phaseTime > 3.0f)
		{
			check(lightCatchUp > 0.0f && mediumCatchUp > lightCatchUp * 1.3f, "the 40 kg box takes longer to reach the hold point than the 10 kg crate ("
				+ std::to_string(mediumCatchUp) + " s against " + std::to_string(lightCatchUp) + " s)");
			next();
		}
	}
	else if (phase == 11)
	{
		// Walking sideways with the 40 kg box at 4 m/s: it is carried along, not trailing towards Break Distance
		const Math::Vector3 from = eye + Math::Vector3(-4.0f * std::min(phaseTime, 1.5f), 0.0f, 0.0f);
		look(from, from + Math::Vector3(0.0f, 0.6f, 1.0f));
		if (phaseTime > 0.5f && phaseTime < 1.5f)
		{
			walkLag = std::max(walkLag, (positionOf(medium) - g->GetHoldPoint()).Length());
		}
		// After stopping (walked towards -x): how far the box goes past the hold point
		if (phaseTime > 1.5f)
		{
			walkOvershoot = std::max(walkOvershoot, g->GetHoldPoint().x - positionOf(medium).x);
		}
		if (phaseTime > 2.0f)
		{
			check(g->IsHolding() && walkLag < 0.5f, "walking with the 40 kg box it is carried along (trails at most " + std::to_string(walkLag) + " m)");
			check(walkOvershoot < 0.03f, "and stops without swinging past the hold point (" + std::to_string(walkOvershoot) + " m past)");
			throwStart = positionOf(medium);
			g->Throw();
			next();
		}
	}
	else if (phase == 12 && phaseTime > 0.25f)
	{
		const float flown = (positionOf(medium) - throwStart).Length();
		check(flown < lightThrow * 0.6f, "and is thrown slower (" + std::to_string(flown) + " m in 0.25 s against " + std::to_string(lightThrow) + " m)");
		// In the air 0.6 m in front of the camera, which faces the wall (+x, 1 m away): picked up, then held 3 m away,
		// behind the wall
		place(crate, eye + Math::Vector3(0.6f, 0.0f, 0.0f));
		look(eye, eye + Math::Vector3(1.0f, 0.0f, 0.0f));
		next();
	}
	else if (phase == 13 && phaseTime > 0.1f)
	{
		if (!g->IsHolding() && phaseTime < 0.3f)
		{
			check(g->Grab(crate), "picked up for the wall test");
			g->SetHoldDistance(3.0f);
		}
		if (phaseTime > 2.0f)
		{
			check(!g->IsHolding() && positionOf(crate).x < base.x + 1.0f, "held into a wall it stops at the wall and is let go (x " + std::to_string(positionOf(crate).x - base.x) + ")");
			check(g->Grab(crate), "picked up once more before stopping");
			g->Release();
			// The basket: one body of five parts, the parts have no actors of their own
			auto compound = basket->GetComponentOfType<CompoundBodyComponent>();
			check(compound->GetActor() && compound->GetPartCount() == 5 && std::fabs(compound->GetMass() - 10.0f) < 0.01f,
				"the basket's five cubes are one 10 kg body (" + std::to_string(compound->GetPartCount()) + " parts, " + std::to_string(compound->GetMass()) + " kg)");
			check(basketWall->GetComponentOfType<MeshComponent>()->GetActor() == nullptr, "its parts make no actors of their own");
			const Math::Vector3 pebbleIn = pebble->GetWorldMatrix().GetPosition() - basket->GetWorldMatrix().GetPosition();
			check(std::fabs(pebbleIn.x) < 0.3f && std::fabs(pebbleIn.z) < 0.3f && pebbleIn.y > 0.05f && pebbleIn.y < 0.3f, "the pebble lies inside it (its walls and bottom collide)");
			// Standing 2 m in front of it (within Reach)
			look(basketStart + Math::Vector3(0.0f, 1.6f, -2.0f), basketStart + Math::Vector3(0.0f, 0.3f, 0.0f));
			check(g->GetAimedObject() == basket && g->CanGrab(basket) && g->Grab() && g->GetHeldObject() == basket, "the Grabbable on the root picks the whole basket up");
			next();
		}
	}
	else if (phase == 14 && phaseTime <= 2.5f)
	{
		// Carried up and sideways, slowly
		look(basketStart + Math::Vector3(0.0f, 1.6f, -2.0f), basketStart + Math::Vector3(0.6f * std::min(phaseTime, 2.0f), 0.3f + 0.6f * std::min(phaseTime, 2.0f), 0.0f));
	}
	else if (phase == 14 && phaseTime > 2.5f)
	{
		const Math::Matrix& root = basket->GetWorldMatrix();
		const Math::Vector3 moved = root.GetPosition() - basketStart;
		const Math::Vector3 wall = basketWall->GetWorldMatrix().GetPosition().Transform(root.GetInverse());
		const Math::Vector3 pebbleIn = pebble->GetWorldMatrix().GetPosition().Transform(root.GetInverse());
		check(g->IsHolding() && moved.y > 0.6f, "it is carried up (" + std::to_string(moved.y) + " m)");
		check((wall - Math::Vector3(-0.33f, 0.25f, 0.0f)).Length() < 0.01f, "its parts move with it, in place");
		check(std::fabs(pebbleIn.x) < 0.33f && std::fabs(pebbleIn.z) < 0.33f && pebbleIn.y > 0.0f && pebbleIn.y < 0.35f,
			"the pebble rides inside (local " + std::to_string(pebbleIn.x) + ", " + std::to_string(pebbleIn.y) + ", " + std::to_string(pebbleIn.z) + ")");
		g->Release();
		StopSimulation();
		next();
	}
	else if (phase == 15)
	{
		static int wait = 0;
		if (++wait == 10)
		{
			const float offset = (positionOf(crate) - crateStart).Length();
			check(!g->IsHolding() && !crateGrab->IsHeld() && offset < 0.001f, "stopping the game drops it and puts the crate back");
			const float basketOffset = (basket->GetWorldMatrix().GetPosition() - basketStart).Length();
			const float wallOffset = (basketWall->GetWorldMatrix().GetPosition() - (basketStart + Math::Vector3(-0.33f, 0.25f, 0.0f))).Length();
			check(basketOffset < 0.001f && wallOffset < 0.001f && !basket->GetComponentOfType<CompoundBodyComponent>()->GetActor(), "and the basket with its parts, the body gone");
			Logger::Warning(failures == 0 ? "GRABTEST RESULT: ALL PASSED" : "GRABTEST RESULT: {} FAILED", failures);
			PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
		}
	}
	if (frame > 30 && phase < 15 && phaseTime > 30.0f)
	{
		check(false, "phase " + std::to_string(phase) + " timed out");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
}
