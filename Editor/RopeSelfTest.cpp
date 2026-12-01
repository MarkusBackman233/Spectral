#include "Editor.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "MeshComponent.h"
#include "RopeComponent.h"
#include "iPhysics.h"
#include "VehicleComponent.h"
#include "ResourceManager.h"
#include "Model.h"
#include "IOManager.h"
#include "iRender.h"
#include "Logger.h"
#include "Script.h"
#include "ScriptComponent.h"
#include <filesystem>
#include <fstream>
#include <cmath>
#include <tuple>

// PhysXManager::PhysicsType values (the Editor project has no PhysX headers)
namespace { enum { StaticActor = 0, DynamicActor = 1, VehicleActor = 2, NoCollision = 3 }; }

namespace
{
	// Drives a rope from Lua: adds it with AddComponentToGameObject, ties its end to another object, lets the start go,
	// ties the start to a world point, lets both go. OnMessage("failures") / ("stage") report back
	const char* RopeLuaTest = R"LUA(
local failures, stage, t = 0, 0, 0
local rope, post, top
local function check(condition, name)
    if condition then LogWarning("ROPETEST PASS: (Lua) " .. name)
    else failures = failures + 1 LogError("ROPETEST FAIL: (Lua) " .. name) end
end
local function f(value) return string.format("%.3f", value) end

function Start()
    AddComponentToGameObject(This, "Rope")
    rope = This:GetRopeComponent()
    check(rope ~= nil, "AddComponentToGameObject(This, \"Rope\") adds a rope")
    if rope == nil then return end
    rope:SetLength(2)
    check(rope:IsStartAttached() and not rope:IsEndAttached() and rope:GetStartObject() == This, "a new rope is tied to its object at the start")
    post = GetGameObjectWithName("RopeTest LuaPost")
    top = This:GetPosition()
end

function Update(dt)
    if rope == nil then return end
    t = t + dt
    if stage == 0 and t > 1 then
        check(rope:IsSimulated() and math.abs(rope:GetLength() - 2) < 0.01, "it is simulated, " .. f(rope:GetLength()) .. " m long")
        local e = rope:GetEndPoint()
        check(math.abs(top.y - 2 - e.y) < 0.05, "it hangs from its object (end " .. f(top.y - e.y) .. " m below)")
        check(#rope:GetPoints() == 13, "GetPoints gives the 13 points")
        rope:AttachEnd(post, post:GetPosition())
        check(rope:IsEndAttached() and rope:GetEndObject() == post, "AttachEnd(object, point) ties the end to another object")
        stage = 1
    elseif stage == 1 and t > 3 then
        local off = (rope:GetEndPoint() - post:GetPosition()):Length()
        check(off < 0.03, "the end was pulled over to it (" .. f(off) .. " m off)")
        rope:DetachStart()
        check(not rope:IsStartAttached() and rope:GetStartObject() == nil, "DetachStart lets the start go")
        stage = 2
    elseif stage == 2 and t > 5 then
        local s = rope:GetStartPoint()
        local off = (rope:GetEndPoint() - post:GetPosition()):Length()
        check(s.y < top.y - 0.5 and off < 0.03, "the start fell, the rope hangs from the other object (start " .. f(top.y - s.y) .. " m lower, end " .. f(off) .. " m off)")
        rope:AttachStart(top)
        check(rope:IsStartAttached() and rope:GetStartObject() == nil, "AttachStart(point) ties the start to the world")
        stage = 3
    elseif stage == 3 and t > 7 then
        local off = (rope:GetStartPoint() - top):Length()
        check(off < 0.03, "and pulls it back up there (" .. f(off) .. " m off)")
        rope:DetachStart()
        rope:DetachEnd()
        check(not rope:IsStartAttached() and not rope:IsEndAttached(), "DetachStart and DetachEnd make it loose")
        stage = 4
    end
end

function OnMessage(name)
    if name == "failures" then return failures end
    if name == "stage" then return stage end
    return 0
end
)LUA";
}

// "-ropetest": far from the level, a rope hanging from an empty object, one tied to a 2 kg box that swings on it, and
// one between two empty objects that sags. Checks the ropes keep their length (joints don't stretch), hang down, hold
// the box, follow a moved end, and are gone after the reset. Closes the editor
void Editor::UpdateRopeSelfTest(float deltaTime)
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-ropetest") != IOManager::LaunchArguments.end();
	if (!enabled)
	{
		return;
	}
	static int frame = 0;
	static int failures = 0;
	static int phase = 0;
	static float phaseTime = 0.0f;
	static GameObject* hanging = nullptr;
	static GameObject* swing = nullptr;
	static GameObject* box = nullptr;
	static GameObject* spanA = nullptr;
	static GameObject* spanB = nullptr;
	static GameObject* loose = nullptr;
	static GameObject* luaRope = nullptr;
	// Elastic ropes holding 5 kg boxes: one stretched by the weight, one that would stretch 2.5 m and hits Max Stretch
	static GameObject* elastic = nullptr;
	static GameObject* elasticStop = nullptr;
	// Towing (like Huge's Colorado): a vehicle with an empty "Hitch" child holding a rope tied to a 5 kg cube
	static GameObject* towVehicle = nullptr;
	static GameObject* hitch = nullptr;
	static GameObject* towCube = nullptr;
	static float towTime = 0.0f;
	static bool towChecked = false;
	static float hitchGap = 0.0f, cubeGap = 0.0f, towLengthError = 0.0f, cubeSpeedMax = 0.0f, vehicleSpeedMax = 0.0f, cubeJump = 0.0f, cubeDistanceMax = 0.0f;
	static Math::Vector3 lastCube;
	static float lastCubeSpeed = -1.0f;
	static std::shared_ptr<Script> luaScript;
	static const Math::Vector3 base(7000.0f, 0.0f, -7000.0f);
	frame++;
	auto check = [](bool condition, const std::string& description)
	{
		if (condition) Logger::Warning("ROPETEST PASS: {}", description);
		else { failures++; Logger::Error("ROPETEST FAIL: {}", description); }
	};
	auto rope = [](GameObject* object) { return object->GetComponentOfType<RopeComponent>(); };
	auto makeRope = [](const std::string& name, const Math::Vector3& position, float length, const std::string& end)
	{
		GameObject* object = ObjectManager::GetInstance()->CreateObject(name);
		object->SetPosition(position);
		auto component = std::static_pointer_cast<RopeComponent>(ComponentFactory::CreateComponent(object, Component::Type::Rope));
		component->GetSettings().Length = length;
		component->GetSettings().EndObject = end;
		object->AddComponent(component);
		return object;
	};
	auto ropeLength = [](const std::vector<Math::Vector3>& points)
	{
		float length = 0.0f;
		for (size_t i = 1; i < points.size(); i++) length += (points[i] - points[i - 1]).Length();
		return length;
	};
	auto str = [](float v) { return std::to_string(v); };
	const float dt = std::min(deltaTime, 0.1f);
	if (IsStarted())
	{
		phaseTime += dt;
	}
	auto next = [&]() { phase++; phaseTime = 0.0f; };

	if (frame == 20)
	{
		GameObject* ground = ObjectManager::GetInstance()->CreateObject("RopeTest Ground");
		auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(ground, Component::Type::Mesh));
		mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
		mesh->SetPhysicsType(StaticActor);
		ground->AddComponent(mesh);
		Math::Matrix world = Math::Matrix::MakeScale(Math::Vector3(20.0f, 1.0f, 20.0f));
		world.SetPosition(base + Math::Vector3(0.0f, -1.0f, 0.0f));
		ground->SetWorldMatrix(world);

		hanging = makeRope("RopeTest Hanging", base + Math::Vector3(-4.0f, 5.0f, 0.0f), 3.0f, "");
		// The box starts 1.5 m to the side of the rope's top: the 2 m rope starts as a V and the box swings
		box = ObjectManager::GetInstance()->CreateObject("RopeTest Box");
		auto boxMesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(box, Component::Type::Mesh));
		boxMesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
		boxMesh->SetPhysicsType(DynamicActor);
		boxMesh->SetMass(2.0f);
		box->AddComponent(boxMesh);
		world = Math::Matrix::MakeScale(Math::Vector3(0.15f, 0.15f, 0.15f));
		world.SetPosition(base + Math::Vector3(1.5f, 4.0f, 0.0f));
		box->SetWorldMatrix(world);
		swing = makeRope("RopeTest Swing", base + Math::Vector3(0.0f, 5.0f, 0.0f), 2.0f, "RopeTest Box");
		rope(swing)->GetSettings().EndOffset = Math::Vector3(0.0f, 1.0f, 0.0f); // the box's top (cube half size 1, scaled)
		spanB = ObjectManager::GetInstance()->CreateObject("RopeTest SpanEnd");
		spanB->SetPosition(base + Math::Vector3(4.0f, 4.0f, 3.0f));
		spanA = makeRope("RopeTest Span", base + Math::Vector3(4.0f, 4.0f, 0.0f), 4.0f, "RopeTest SpanEnd");

		// A loose rope (Attach Start off) on an object turned 90 degrees about z: laid out sideways 1.5 m up, it falls
		// and lies on the ground along that direction
		loose = makeRope("RopeTest Loose", Math::Vector3(), 3.0f, "");
		rope(loose)->GetSettings().AttachStart = false;
		Math::Matrix turned = Math::Matrix::MakeRotationZ(3.14159265f * 0.5f);
		turned.SetPosition(base + Math::Vector3(0.0f, 1.5f, -4.0f));
		loose->SetWorldMatrix(turned);
		const Math::Vector3 lay = rope(loose)->GetLayDirection();
		check(std::fabs(lay.y) < 0.01f && std::fabs(std::fabs(lay.x) - 1.0f) < 0.01f, "the object's rotation decides the lay direction (" + str(lay.x) + ", " + str(lay.y) + ", " + str(lay.z) + ")");
		// The editor's end handle: without an End Object it sets the Length along the lay direction
		const Math::Vector3 start = rope(loose)->GetHandleWorld(RopeComponent::HandleStart);
		const Math::Vector3 end = rope(loose)->GetHandleWorld(RopeComponent::HandleEnd);
		check((end - start).Length() > 2.99f && (end - start).Length() < 3.01f, "the free end handle is Length along it");
		rope(loose)->SetHandleWorld(RopeComponent::HandleEnd, start + lay * 2.5f + Math::Vector3(0.0f, 0.7f, 0.0f));
		check(std::fabs(rope(loose)->GetSettings().Length - 2.5f) < 0.01f, "moving the free end handle sets the Length (" + str(rope(loose)->GetSettings().Length) + ")");
		rope(loose)->SetHandleWorld(RopeComponent::HandleEnd, start + lay * 3.0f);
		// The start handle sets Start Offset (local to the object), and back
		rope(swing)->SetHandleWorld(RopeComponent::HandleStart, swing->GetPosition() + Math::Vector3(0.0f, 0.2f, 0.0f));
		const Math::Vector3 offset = rope(swing)->GetSettings().StartOffset;
		check(std::fabs(offset.y - 0.2f) < 0.001f, "moving the start handle sets Start Offset (" + str(offset.y) + ")");
		rope(swing)->GetSettings().StartOffset = Math::Vector3(0.0f, 0.0f, 0.0f);
		// The tow vehicle on its own ground, facing +z, the cube lying 2.5 m behind its hitch
		{
			const Math::Vector3 tow = base + Math::Vector3(0.0f, 0.0f, 100.0f);
			auto towMesh = [&](const std::string& name, const char* model, const Math::Vector3& position, const Math::Vector3& scale, int physicsType, float mass, GameObject* parent)
			{
				GameObject* object = ObjectManager::GetInstance()->CreateObject(name);
				auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(object, Component::Type::Mesh));
				mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>(model));
				mesh->SetPhysicsType(physicsType);
				mesh->SetMass(mass);
				object->AddComponent(mesh);
				Math::Matrix world = Math::Matrix::MakeScale(scale);
				world.SetPosition(position);
				object->SetWorldMatrix(world);
				if (parent) object->SetParent(parent);
				return object;
			};
			towMesh("RopeTest TowGround", "Default Cube", tow + Math::Vector3(0.0f, -1.0f, 30.0f), Math::Vector3(40.0f, 1.0f, 80.0f), StaticActor, 1.0f, nullptr);
			towVehicle = ObjectManager::GetInstance()->CreateObject("RopeTest TowVehicle");
			towVehicle->SetPosition(tow);
			auto vehicle = std::static_pointer_cast<VehicleComponent>(ComponentFactory::CreateComponent(towVehicle, Component::Type::Vehicle));
			towVehicle->AddComponent(vehicle);
			towMesh("Body", "Default Cube", tow + Math::Vector3(0.0f, 0.85f, 0.0f), Math::Vector3(0.9f, 0.35f, 2.0f), VehicleActor, 1.0f, towVehicle);
			const float x = 0.85f, z = 1.35f, r = 0.35f;
			for (const auto& [name, wx, wz] : { std::tuple<const char*, float, float>{ "WheelFL", x, z }, { "WheelFR", -x, z }, { "WheelRL", x, -z }, { "WheelRR", -x, -z } })
			{
				towMesh(name, "Default Cylinder", tow + Math::Vector3(wx, r, wz), Math::Vector3(0.12f, r, r), NoCollision, 1.0f, towVehicle);
			}
			vehicle->AutoSetupWheels();
			// The hitch: an empty object (no body of its own) under the vehicle, behind the body
			hitch = ObjectManager::GetInstance()->CreateObject("RopeTest Hitch");
			hitch->SetPosition(tow + Math::Vector3(0.0f, 0.6f, -2.15f));
			hitch->SetParent(towVehicle);
			auto towRope = std::static_pointer_cast<RopeComponent>(ComponentFactory::CreateComponent(hitch, Component::Type::Rope));
			towRope->GetSettings().Length = 2.8f;
			towRope->GetSettings().EndObject = "RopeTest TowCube"; // tied at its center, as in Huge
			hitch->AddComponent(towRope);
			towCube = towMesh("RopeTest TowCube", "Default Cube", tow + Math::Vector3(0.0f, 0.31f, -4.65f), Math::Vector3(0.31f, 0.31f, 0.31f), DynamicActor, 5.0f, nullptr);
		}

		// Elastic: 2 m, 500 N/m, a 5 kg box stretches it 49 / 500 = 0.1 m. The second at 20 N/m would stretch 2.5 m, Max
		// Stretch 25% stops it at 0.5 m
		auto elasticRope = [&](const std::string& name, const Math::Vector3& top, float stiffness, float maxStretch)
		{
			GameObject* load = ObjectManager::GetInstance()->CreateObject(name + " Box");
			auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(load, Component::Type::Mesh));
			mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
			mesh->SetPhysicsType(DynamicActor);
			mesh->SetMass(5.0f);
			load->AddComponent(mesh);
			Math::Matrix world = Math::Matrix::MakeScale(Math::Vector3(0.15f, 0.15f, 0.15f));
			world.SetPosition(top + Math::Vector3(0.0f, -2.15f, 0.0f));
			load->SetWorldMatrix(world);
			GameObject* object = makeRope(name, top, 2.0f, name + " Box");
			auto& settings = rope(object)->GetSettings();
			settings.EndOffset = Math::Vector3(0.0f, 1.0f, 0.0f);
			settings.Elastic = true;
			settings.Stiffness = stiffness;
			settings.MaxStretch = maxStretch;
			return object;
		};
		elastic = elasticRope("RopeTest Elastic", base + Math::Vector3(10.0f, 5.0f, 0.0f), 500.0f, 0.5f);
		elasticStop = elasticRope("RopeTest ElasticStop", base + Math::Vector3(12.0f, 5.0f, 0.0f), 20.0f, 0.25f);

		// The Lua driven rope: an empty object with only a script, the post its end gets tied to 1.2 m away
		const std::filesystem::path luaFile = std::filesystem::temp_directory_path() / "SpectralRopeTest.lua";
		{
			std::ofstream stream(luaFile);
			stream << RopeLuaTest;
		}
		GameObject* post = ObjectManager::GetInstance()->CreateObject("RopeTest LuaPost");
		post->SetPosition(base + Math::Vector3(-2.8f, 3.5f, 5.0f));
		luaRope = ObjectManager::GetInstance()->CreateObject("RopeTest Lua");
		luaRope->SetPosition(base + Math::Vector3(-4.0f, 3.5f, 5.0f));
		luaScript = std::make_shared<Script>();
		luaScript->m_filename = luaFile.filename().string();
		luaScript->SetPath(luaFile);
		auto scriptComponent = std::make_shared<ScriptComponent>(luaRope);
		scriptComponent->SetScript(luaScript);
		luaRope->AddComponent(scriptComponent);
		luaScript = scriptComponent->GetScript(); // the component runs its own instance
		m_gameFullscreen = false;
	}
	else if (frame == 30)
	{
		StartSimulation();
		phase = 1;
		phaseTime = 0.0f;
	}
	if (frame <= 30)
	{
		return;
	}

	if (towVehicle && phase >= 1 && phase <= 3 && !towChecked)
	{
		towTime += dt;
		auto vehicle = towVehicle->GetComponentOfType<VehicleComponent>();
		auto towRope = hitch->GetComponentOfType<RopeComponent>();
		const Math::Vector3 cube = towCube->GetPosition();
		if (towTime > 1.0f)
		{
			vehicle->SetInput(0.7f, 0.0f, 0.0f);
		}
		if (towTime > 2.0f && dt > 0.0f)
		{
			// Everything as drawn: the rope's start on the hitch, its end on the cube, its length, the cube's speed
			const std::vector<Math::Vector3> points = towRope->GetPoints();
			if (points.size() == 13)
			{
				hitchGap = std::max(hitchGap, (points.front() - hitch->GetPosition()).Length());
				cubeGap = std::max(cubeGap, (points.back() - cube).Length());
				towLengthError = std::max(towLengthError, std::fabs(ropeLength(points) - 2.8f));
			}
			const float cubeSpeed = (cube - lastCube).Length() / dt;
			if (lastCubeSpeed >= 0.0f)
			{
				// Speed change between two frames: a yanked or jittering cube jumps
				cubeJump = std::max(cubeJump, std::fabs(cubeSpeed - lastCubeSpeed));
			}
			lastCubeSpeed = cubeSpeed;
			cubeSpeedMax = std::max(cubeSpeedMax, cubeSpeed);
			vehicleSpeedMax = std::max(vehicleSpeedMax, std::fabs(vehicle->GetSpeed()));
			cubeDistanceMax = std::max(cubeDistanceMax, (cube - hitch->GetPosition()).Length());
		}
		lastCube = cube;
		if (towTime > 8.5f)
		{
			towChecked = true;
			vehicle->SetInput(0.0f, 0.0f, 0.0f);
			check(vehicleSpeedMax > 4.0f, "the vehicle tows the cube (" + str(vehicleSpeedMax) + " m/s)");
			check(hitchGap < 0.03f, "the rope stays on the hitch, an empty object under the vehicle (" + str(hitchGap) + " m at most)");
			check(cubeGap < 0.05f && cubeDistanceMax < 2.85f, "and on the cube, which follows within the rope's length (" + str(cubeGap) + " m off, " + str(cubeDistanceMax) + " m behind)");
			check(towLengthError < 0.08f, "the rope keeps its length while towing (" + str(towLengthError) + " m off at most)");
			check(cubeSpeedMax < vehicleSpeedMax + 2.0f && cubeJump < 3.0f, "the cube moves smoothly (" + str(cubeSpeedMax) + " m/s at most, speed jumps up to " + str(cubeJump) + " m/s a frame)");
		}
	}

	if (phase == 1 && phaseTime > 4.0f)
	{
		const Math::Vector3 top = hanging->GetPosition();
		std::vector<Math::Vector3> points = rope(hanging)->GetPoints();
		check(points.size() == 13, "the hanging rope is simulated with 12 segments (" + std::to_string(points.size()) + " points)");
		if (points.size() == 13)
		{
			check((points.front() - top).Length() < 0.02f, "it starts at its object (" + str((points.front() - top).Length()) + " m off)");
			check(std::fabs(ropeLength(points) - 3.0f) < 0.06f, "it keeps its length (" + str(ropeLength(points)) + " m of 3)");
			check(points.back().y < top.y - 2.9f && std::fabs(points.back().x - top.x) < 0.1f && std::fabs(points.back().z - top.z) < 0.1f,
				"and hangs straight down (end " + str(top.y - points.back().y) + " m below)");
		}

		points = rope(swing)->GetPoints();
		const Math::Vector3 boxTop = Math::Vector3(0.0f, 1.0f, 0.0f).Transform(box->GetWorldMatrix());
		check(points.size() == 13, "the rope with the box is simulated");
		if (points.size() == 13)
		{
			check((points.back() - boxTop).Length() < 0.05f, "its end stays on the box (" + str((points.back() - boxTop).Length()) + " m off)");
			check(std::fabs(ropeLength(points) - 2.0f) < 0.06f, "it doesn't stretch under the box (" + str(ropeLength(points)) + " m of 2)");
		}
		check(box->GetPosition().y < 4.0f && box->GetPosition().y > 2.5f, "the box swings down on it, held up (y " + str(box->GetPosition().y - base.y) + ")");

		points = rope(spanA)->GetPoints();
		check(points.size() == 13, "the span rope is simulated");
		if (points.size() == 13)
		{
			const Math::Vector3 a = spanA->GetPosition(), b = spanB->GetPosition();
			check((points.front() - a).Length() < 0.02f && (points.back() - b).Length() < 0.02f, "it is tied at both ends ("
				+ str((points.front() - a).Length()) + ", " + str((points.back() - b).Length()) + " m off)");
			check(points[6].y < a.y - 0.8f, "and sags between them (middle " + str(a.y - points[6].y) + " m low)");
		}
		// The loose rope fell and lies on the ground (its top at y 0), stretched out along its lay direction
		points = rope(loose)->GetPoints();
		check(points.size() == 13, "the loose rope is simulated");
		if (points.size() == 13)
		{
			float highest = -1.0e9f;
			for (const Math::Vector3& point : points) highest = std::max(highest, point.y - base.y);
			const float spread = std::fabs(points.back().x - points.front().x);
			check(highest < 0.1f, "it fell to the ground (highest point " + str(highest) + " m)");
			check(spread > 2.5f && std::fabs(ropeLength(points) - 3.0f) < 0.06f, "and lies along its lay direction (" + str(spread) + " m along x, " + str(ropeLength(points)) + " m long)");
		}
		// The elastic ropes, settled under their boxes
		{
			const float stretched = rope(elastic)->GetStretchedLength();
			check(rope(elastic)->GetPoints().size() == 13 && stretched > 2.07f && stretched < 2.15f, "an elastic rope stretches under a 5 kg box as its Stiffness says (" + str(stretched) + " m of 2, expected about 2.10)");
			const float stopped = rope(elasticStop)->GetStretchedLength();
			// The stop is a second distance joint
			check(stopped > 2.44f && stopped < 2.56f, "a soft one stops at Max Stretch (" + str(stopped) + " m, 25% = 2.5)");
			const float rigid = rope(swing)->GetStretchedLength();
			// (the drawn rope, pulled straight by the joint holding the box at 2 m, is solved to within 1%)
			check(std::fabs(rigid - 2.0f) < 0.02f, "a rope that isn't elastic doesn't stretch under its box (" + str(rigid) + " m of 2)");
		}
		// Moving the hanging rope's object: the pinned start follows
		hanging->SetPosition(hanging->GetPosition() + Math::Vector3(1.0f, 0.0f, 0.0f));
		// And the span's far end 0.5 m further: the rope is tied at both ends, its end anchor catches up over frames
		spanB->SetPosition(spanB->GetPosition() + Math::Vector3(0.0f, 0.0f, 0.5f));
		next();
	}
	else if (phase == 2 && phaseTime > 3.0f)
	{
		const std::vector<Math::Vector3> points = rope(hanging)->GetPoints();
		const Math::Vector3 top = hanging->GetPosition();
		check(points.size() == 13 && (points.front() - top).Length() < 0.02f && std::fabs(points.back().x - top.x) < 0.15f,
			"a moved object takes the rope's start along");
		const std::vector<Math::Vector3> span = rope(spanA)->GetPoints();
		check(span.size() == 13 && (span.back() - spanB->GetPosition()).Length() < 0.02f && std::fabs(ropeLength(span) - 4.0f) < 0.08f,
			"a moved end object takes the span's end along (" + (span.empty() ? std::string("no rope") : str((span.back() - spanB->GetPosition()).Length()) + " m off, " + str(ropeLength(span)) + " m long") + ")");
		// Further than the 4 m rope reaches (5.5 m from the start): its end stops where the rope is tight
		spanB->SetPosition(spanB->GetPosition() + Math::Vector3(0.0f, 0.0f, 2.0f));
		next();
	}
	else if (phase == 3 && phaseTime > 2.0f)
	{
		// The Lua rope, loose for the last 2 s: it fell to the ground
		{
			const double luaFailures = luaScript->OnMessage("failures", 0.0, nullptr);
			const double luaStage = luaScript->OnMessage("stage", 0.0, nullptr);
			check(luaStage == 4.0 && luaFailures == 0.0, "the Lua script went through all its steps without failures (stage " + std::to_string(luaStage) + ")");
			auto luaComponent = luaRope->GetComponentOfType<RopeComponent>();
			std::vector<Math::Vector3> points = luaComponent ? luaComponent->GetPoints() : std::vector<Math::Vector3>();
			float highest = -1.0e9f;
			for (const Math::Vector3& point : points) highest = std::max(highest, point.y - base.y);
			check(points.size() == 13 && highest < 0.1f, "let go by Lua, the rope fell to the ground (highest point " + str(highest) + " m)");
		}
		const std::vector<Math::Vector3> span = rope(spanA)->GetPoints();
		const float reached = span.empty() ? 0.0f : (span.back() - spanA->GetPosition()).Length();
		check(span.size() == 13 && reached > 3.9f && reached <= 4.0f && std::fabs(ropeLength(span) - 4.0f) < 0.08f,
			"an end object moved out of reach: the rope is pulled tight and holds (end " + str(reached) + " m from the start, rope " + str(ropeLength(span)) + " m)");
		StopSimulation();
		next();
	}
	else if (phase == 4)
	{
		static int wait = 0;
		if (++wait == 10)
		{
			check(rope(hanging)->GetPoints().empty() && rope(swing)->GetPoints().empty() && rope(spanA)->GetPoints().empty() && rope(loose)->GetPoints().empty(), "stopping the game removes the ropes");
			check((box->GetPosition() - (base + Math::Vector3(1.5f, 4.0f, 0.0f))).Length() < 0.001f, "and puts the box back");
			Logger::Warning(failures == 0 ? "ROPETEST RESULT: ALL PASSED" : "ROPETEST RESULT: {} FAILED", failures);
			PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
		}
	}
	if (frame > 30 && phase < 4 && phaseTime > 30.0f)
	{
		check(false, "phase " + std::to_string(phase) + " timed out");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
}

void Editor::UpdateRopeDriveTest(float deltaTime)
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-ropedrivetest") != IOManager::LaunchArguments.end();
	if (!enabled)
	{
		return;
	}
	static int frame = 0;
	static GameObject* vehicleObject = nullptr;
	static RopeComponent* rope = nullptr;
	static float time = 0.0f, nextLog = 0.0f;
	static Math::Vector3 lastEnd;
	static bool exploded = false;
	frame++;
	if (frame == 60)
	{
		for (const auto& weak : ObjectManager::GetInstance()->GetComponentsOfType(Component::Type::Rope))
		{
			auto component = std::static_pointer_cast<RopeComponent>(weak.lock());
			if (!component) continue;
			for (GameObject* parent = component->GetOwner(); parent; parent = parent->GetParent())
			{
				if (parent->GetComponentOfType<VehicleComponent>())
				{
					vehicleObject = parent;
					rope = component.get();
					break;
				}
			}
			if (rope) break;
		}
		if (!rope)
		{
			Logger::Error("ROPEDRIVE: no vehicle with a rope under it in this scene");
			PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
			return;
		}
		const auto& settings = rope->GetSettings();
		Logger::Warning("ROPEDRIVE: vehicle {}, rope on {}: Length {} Segments {} Damping {} Elastic {} End {}", vehicleObject->GetName(), rope->GetOwner()->GetName(),
			settings.Length, settings.Segments, settings.Damping, settings.Elastic, settings.EndObject);
		// The vehicle's own script (no driver: handbrake on) would override the test's input. Never saved
		if (auto script = vehicleObject->GetComponentOfType<ScriptComponent>())
		{
			vehicleObject->RemoveComponent(script);
		}
		m_gameFullscreen = false;
		StartSimulation();
		return;
	}
	if (frame < 60 || rope == nullptr || !IsStarted())
	{
		return;
	}
	const float dt = std::min(deltaTime, 0.1f);
	time += dt;
	auto vehicle = vehicleObject->GetComponentOfType<VehicleComponent>();
	// 1 s standing, full throttle, a left and a right turn, braking, throttle again
	float throttle = 0.0f, steer = 0.0f;
	// "-ropeidle": the vehicle stands still, to see whether the rope settles
	static const bool idle = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-ropeidle") != IOManager::LaunchArguments.end();
	if (!idle && time > 1.0f && time < 9.0f) throttle = 1.0f;
	if (time > 4.0f && time < 5.5f) steer = -0.6f;
	if (time > 5.5f && time < 7.0f) steer = 0.6f;
	if (!idle && time > 9.0f && time < 10.5f) throttle = -1.0f;
	if (!idle && time > 10.5f) throttle = 1.0f;
	vehicle->SetInput(throttle, steer, 0.0f);

	const std::vector<Math::Vector3> points = rope->GetPoints();
	const Math::Vector3 end = points.empty() ? Math::Vector3() : points.back();
	// How fast the drawn points move, frame to frame
	static std::vector<Math::Vector3> lastPoints;
	float pointMax = 0.0f, pointMean = 0.0f;
	int pointWorst = -1;
	if (lastPoints.size() == points.size() && dt > 0.0f)
	{
		for (size_t i = 0; i < points.size(); i++)
		{
			const float speed = (points[i] - lastPoints[i]).Length() / dt;
			if (speed > pointMax) pointWorst = static_cast<int>(i);
			pointMax = std::max(pointMax, speed);
			pointMean += speed / static_cast<float>(points.size());
		}
	}
	lastPoints = points;
	// How far the hitch (the rope's object) and the cube move frame to frame, the most since the last log line
	static Math::Vector3 lastHitch, lastCube;
	static float hitchMove = 0.0f, cubeMove = 0.0f;
	const Math::Vector3 hitchNow = rope->GetOwner()->GetPosition();
	GameObject* cubeObject = rope->GetAttachedObject(RopeComponent::HandleEnd);
	const Math::Vector3 cubeNow = cubeObject ? cubeObject->GetPosition() : Math::Vector3();
	if (frame > 62)
	{
		hitchMove = std::max(hitchMove, (hitchNow - lastHitch).Length());
		cubeMove = std::max(cubeMove, (cubeNow - lastCube).Length());
	}
	lastHitch = hitchNow;
	lastCube = cubeNow;
	float linear = 0.0f, angular = 0.0f;
	rope->GetSegmentSpeeds(linear, angular);
	const float stretched = rope->GetStretchedLength();
	if (!exploded && (!(linear < 200.0f) || !(stretched < rope->GetCurrentLength() * 3.0f)))
	{
		exploded = true;
		Logger::Error("ROPEDRIVE EXPLODED at t {}: segment speed {} m/s, {} rad/s, length {}", time, linear, angular, stretched);
	}
	if (time >= nextLog || exploded)
	{
		nextLog = time + 0.1f;
		const float endSpeed = dt > 0.0f ? (end - lastEnd).Length() / dt : 0.0f;
		const Math::Vector3 start = points.empty() ? Math::Vector3() : points.front();
		float aboveGround = -1.0f;
		if (pointWorst >= 0)
		{
			const Physics::RaycastHit ground = Physics::RaycastStatic(points[pointWorst] + Math::Vector3(0.0f, 1.0f, 0.0f), Math::Vector3(0.0f, -1.0f, 0.0f), 5.0f);
			aboveGround = ground.hasHit ? ground.distance - 1.0f : -1.0f;
		}
		Logger::Warning("ROPEDRIVE t {:.2f} car {:.2f} m/s | rope {:.3f} m (built {:.3f}), ends {:.2f} m apart | drawn points max {:.3f} (#{} {:.3f} m above ground) mean {:.3f} m/s | end {:.2f} m/s | hitch moved {:.4f} cube {:.4f} m a frame at most",
			time, vehicle->GetSpeed(), stretched, rope->GetCurrentLength(), (end - start).Length(), pointMax, pointWorst, aboveGround, pointMean, endSpeed, hitchMove, cubeMove);
		hitchMove = cubeMove = 0.0f;
	}
	lastEnd = end;
	if (time > 13.0f || exploded)
	{
		Logger::Warning(exploded ? "ROPEDRIVE RESULT: EXPLODED" : "ROPEDRIVE RESULT: OK");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
}
