#include "Editor.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "MeshComponent.h"
#include "TerrainComponent.h"
#include "GrabbableComponent.h"
#include "GrabberComponent.h"
#include "LightComponent.h"
#include "MathFunctions.h"
#include "SceneManager.h"
#include "Scene.h"
#include "TreeCutting.h"
#include "TreeGenerator.h"
#include "ResourceManager.h"
#include "Model.h"
#include "IOManager.h"
#include "iRender.h"
#include "Logger.h"
#include "iPhysics.h"
#include <cfloat>
#include <cmath>

// "-treecuttest": a generated tree painted on a small terrain and one shown by a mesh component, far from the level
// (Oak_3.model when the project has it, else a generated oak). Fells the painted one (stump, falling trunk, branches on
// joints), checks it lands, cuts the log three times (mass is kept), fells the mesh object, and that stopping the game
// removes every piece and puts both trees back. Saves treecut_felled.bmp and treecut_cut.bmp next to the exe. Closes
// the editor
void Editor::UpdateTreeCutSelfTest(float deltaTime)
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-treecuttest") != IOManager::LaunchArguments.end();
	if (!enabled)
	{
		return;
	}
	static int frame = 0;
	static int failures = 0;
	static int phase = 0;
	static float phaseTime = 0.0f;
	static GameObject* camera = nullptr;
	static GameObject* terrainObject = nullptr;
	static GameObject* meshTree = nullptr;
	static std::shared_ptr<Model> model;
	static size_t paintedBefore = 0;
	static float logStartHeight = 0.0f;
	static float massBefore = 0.0f;
	static int cutsDone = 0;
	static int piecesBeforeCuts = 0;
	static GameObject* carried = nullptr;
	static GameObject* cutBranch = nullptr;
	static std::vector<GameObject*> cutBranches;
	static std::vector<GameObject*> piecesBefore; // Before the branch cuts, not cut off already
	static GameObject* box = nullptr;
	static Math::Vector3 boxStart;
	static GameObject* slopeTree = nullptr;
	static GameObject* bigTree = nullptr;
	static Math::Vector3 bigBottom, bigAxis;
	static GameObject* rootPiece = nullptr;
	static GameObject* heavyLog = nullptr;
	static Math::Vector3 dragFrom, dragFront, dragStart;
	static GameObject* slopeLog = nullptr;
	static Math::Vector3 slopeLogStart;
	static const Math::Vector3 base(7000.0f, 0.0f, -7000.0f);
	static const Math::Vector3 meshTreeAt = base + Math::Vector3(-22.0f, 0.0f, 0.0f);
	static const Math::Vector3 rampCenter = base + Math::Vector3(70.0f, 4.0f, 0.0f);
	static const float rampAngle = 15.0f;
	frame++;
	auto check = [](bool condition, const std::string& description)
	{
		if (condition) Logger::Warning("TREECUTTEST PASS: {}", description);
		else { failures++; Logger::Error("TREECUTTEST FAIL: {}", description); }
	};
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
	struct Pieces
	{
		int Stumps = 0;
		int Logs = 0;
		int Branches = 0;
		int Attached = 0;
		int Broken = 0;
		float DynamicMass = 0.0f;
		GameObject* LargestLog = nullptr;
		float LargestLogLength = 0.0f;
	};
	auto countPieces = []()
	{
		Pieces pieces;
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			auto piece = object->GetComponentOfType<TreePieceComponent>();
			if (!piece || !object->IsActive())
			{
				continue;
			}
			if (piece->IsStump())
			{
				pieces.Stumps++;
				continue;
			}
			pieces.DynamicMass += piece->GetMass();
			if (object->GetName().find(" Log") != std::string::npos)
			{
				pieces.Logs++;
				if (piece->GetLength() > pieces.LargestLogLength)
				{
					pieces.LargestLogLength = piece->GetLength();
					pieces.LargestLog = object.get();
				}
			}
			else
			{
				pieces.Branches++;
			}
			pieces.Attached += piece->IsAttached() ? 1 : 0;
			pieces.Broken += piece->HadJoint() && !piece->IsAttached() ? 1 : 0;
		}
		return pieces;
	};
	auto terrain = [&]() { return terrainObject ? terrainObject->GetComponentOfType<TerrainComponent>() : nullptr; };
	auto painted = [&]()
	{
		auto t = terrain();
		if (!t || !t->GetData() || !model) return size_t(0);
		auto it = t->GetData()->Details.find(model->GetFilename());
		return it == t->GetData()->Details.end() ? size_t(0) : it->second.size();
	};
	const float dt = std::min(deltaTime, 0.1f);
	if (IsStarted())
	{
		phaseTime += dt;
	}
	auto next = [&]() { phase++; phaseTime = 0.0f; };

	if (frame == 20)
	{
		model = ResourceManager::GetInstance()->GetResource<Model>("Oak_3.model", true);
		if (!model)
		{
			auto asset = TreeGen::BuildTree(TreeGen::MakePreset("Oak"), "TreeCutTestOak", false);
			model = asset ? asset->Model : nullptr;
			if (model)
			{
				ResourceManager::GetInstance()->AddResource<Model>(model);
			}
		}
		check(model != nullptr, "a tree model to cut");
		if (!model)
		{
			PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
			return;
		}
		Logger::Warning("TREECUTTEST: cutting {}", model->GetFilename());

		// A flat 64 m terrain centered on base with the tree painted in the middle
		terrainObject = ObjectManager::GetInstance()->CreateObject("TreeCutTest Terrain");
		terrainObject->SetPosition(base - Math::Vector3(32.0f, 0.0f, 32.0f));
		auto component = std::static_pointer_cast<TerrainComponent>(ComponentFactory::CreateComponent(terrainObject, Component::Type::Terrain));
		terrainObject->AddComponent(component);
		component->CreateFlat(64, 1.0f, 0.0f);
		TerrainDetailType detail;
		detail.Model = model;
		component->GetDetailTypes().push_back(detail);
		Math::Matrix pose = Math::Matrix::MakeRotationY(0.7f);
		pose.SetPosition(Math::Vector3(32.0f, -0.15f, 32.0f));
		component->GetData()->Details[model->GetFilename()].push_back(pose);
		component->GetData()->DetailsChanged();
		paintedBefore = painted();

		// The same tree on a mesh component, a bit smaller
		meshTree = ObjectManager::GetInstance()->CreateObject("TreeCutTest Mesh Tree");
		auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(meshTree, Component::Type::Mesh));
		mesh->SetMesh(model);
		mesh->SetPhysicsType(0); // Static, the triangles of the model
		meshTree->AddComponent(mesh);
		Math::Matrix world = Math::Matrix::MakeScale(Math::Vector3(0.8f, 0.8f, 0.8f));
		world.SetPosition(meshTreeAt - Math::Vector3(0.0f, 0.1f, 0.0f));
		meshTree->SetWorldMatrix(world);

		for (const auto& weak : ObjectManager::GetInstance()->GetComponentsOfType(Component::Type::Camera))
		{
			if (auto c = weak.lock()) c->GetOwner()->SetEnabled(false);
		}
		camera = ObjectManager::GetInstance()->CreateObject("TreeCutTest Camera");
		camera->AddComponent(ComponentFactory::CreateComponent(camera, Component::Type::Camera));
		look(base + Math::Vector3(-10.0f, 7.0f, -20.0f), base + Math::Vector3(-4.0f, 1.0f, 5.0f));
		// Clear air, a sun (the project's empty scene has none)
		SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings().FogColor.w = 0.0f;
		GameObject* sun = ObjectManager::GetInstance()->CreateObject("TreeCutTest Sun");
		auto light = std::static_pointer_cast<LightComponent>(ComponentFactory::CreateComponent(sun, Component::Type::Light));
		sun->AddComponent(light);
		light->GetLight()->Type = Light::LightType::Directional;
		sun->SetWorldMatrix(Math::Matrix::MakeRotationX(Math::ConvertToRadians(50.0f)) * Math::Matrix::MakeRotationY(Math::ConvertToRadians(30.0f)));
		m_gameFullscreen = false;
	}
	else if (frame == 30)
	{
		StartSimulation();
		phase = 1;
		phaseTime = 0.0f;
	}
	if (frame <= 30 || !model)
	{
		return;
	}

	if (phase == 1 && phaseTime > 1.0f)
	{
		check(TreeCutting::IsCuttable(model), "the model's branches are readable");
		const Math::Vector3 from = base + Math::Vector3(0.0f, 1.0f, -3.0f);
		check(!TreeCutting::CanCut(base + Math::Vector3(0.0f, 3.0f, -1.5f), Math::Vector3(0.0f, -1.0f, 0.0f), 5.0f), "aiming at the ground beside it cuts nothing");
		check(TreeCutting::CanCut(from, Math::Vector3(0.0f, 0.0f, 1.0f), 5.0f), "aiming at the trunk can cut");
		check(TreeCutting::Cut(from, Math::Vector3(0.0f, 0.0f, 1.0f), 5.0f), "the painted tree is felled");
		next();
	}
	else if (phase == 2 && phaseTime > 0.2f)
	{
		const Pieces pieces = countPieces();
		check(painted() + 1 == paintedBefore, "the painted copy is taken off the terrain");
		check(pieces.Stumps == 1 && pieces.Logs == 1, "a stump and a trunk (" + std::to_string(pieces.Stumps) + ", " + std::to_string(pieces.Logs) + ")");
		check(pieces.Branches >= 3 && pieces.Attached >= 3, "main branches on their own bodies, held by joints (" + std::to_string(pieces.Branches) + " branches, "
			+ std::to_string(pieces.Attached) + " held)");
		logStartHeight = pieces.LargestLog ? pieces.LargestLog->GetWorldMatrix().GetPosition().y - base.y : 0.0f;
		Logger::Warning("TREECUTTEST: trunk {:.1f} m long, {:.0f} kg moving, middle at {:.2f} m", pieces.LargestLogLength, pieces.DynamicMass, logStartHeight);
		// The oak has 30 main branches, the top 1.5 m of the trunk is 12.9 m above the cut: the thinnest top ones and
		// the trunk's tip are dropped
		check(pieces.Branches < 30 && pieces.LargestLogLength < 12.0f, "the top of the crown is dropped (" + std::to_string(pieces.Branches) + " of 30 main branches kept, trunk " +
			std::to_string(pieces.LargestLogLength) + " of 12.9 m)");
		next();
	}
	else if (phase == 3 && phaseTime <= 7.0f)
	{
		// How the fall goes: branches held and the trunk's height, every quarter second
		static float nextReport = 0.0f;
		if (phaseTime >= nextReport)
		{
			nextReport += 0.25f;
			const Pieces pieces = countPieces();
			Logger::Warning("TREECUTTEST: {:.2f} s: {} branches held, trunk middle at {:.2f} m", phaseTime, pieces.Attached,
				pieces.LargestLog ? pieces.LargestLog->GetWorldMatrix().GetPosition().y - base.y : -1.0f);
		}
	}
	else if (phase == 3 && phaseTime > 7.0f)
	{
		const Pieces pieces = countPieces();
		const float height = pieces.LargestLog ? pieces.LargestLog->GetWorldMatrix().GetPosition().y - base.y : 99.0f;
		// The trunk's up axis is the object's y row: lying down it is about horizontal
		const Math::Vector3 axis = pieces.LargestLog ? Math::Vector3(pieces.LargestLog->GetWorldMatrix().data[1][0], pieces.LargestLog->GetWorldMatrix().data[1][1], pieces.LargestLog->GetWorldMatrix().data[1][2]) : Math::Vector3(0.0f, 1.0f, 0.0f);
		check(height < logStartHeight * 0.5f, "the trunk fell (its middle from " + std::to_string(logStartHeight) + " m to " + std::to_string(height) + " m)");
		check(std::fabs(axis.y) < 0.5f, "and lies on the ground (axis y " + std::to_string(axis.y) + ")");
		Logger::Warning("TREECUTTEST: after the fall {} branches held, {} broke off", pieces.Attached, pieces.Broken);
		// From the side of the fallen tree for the screenshot
		if (pieces.LargestLog)
		{
			const Math::Vector3 middle = pieces.LargestLog->GetWorldMatrix().GetPosition();
			look(middle + Math::Vector3(-11.0f, 5.0f, -3.0f), middle);
		}
		RequestScreenshot(IOManager::ExecutableDirectory / "treecut_felled.bmp");
		next();
	}
	else if (phase == 4 && phaseTime > 0.5f)
	{
		// Three cuts across the lying log, straight down onto it at its middle and 1.5 m to either side
		const Pieces pieces = countPieces();
		if (cutsDone == 0)
		{
			massBefore = pieces.DynamicMass;
			piecesBeforeCuts = pieces.Logs + pieces.Branches;
		}
		GameObject* log = pieces.LargestLog;
		if (log && cutsDone < 3)
		{
			const Math::Matrix& world = log->GetWorldMatrix();
			Math::Vector3 axis(world.data[1][0], world.data[1][1], world.data[1][2]);
			axis.Normalize();
			const float offsets[3] = { 0.0f, 1.5f, -1.5f };
			// After a cut the largest log is a half, its middle moved: cut it in its middle again
			const Math::Vector3 at = world.GetPosition() + axis * (cutsDone == 0 ? offsets[0] : 0.0f);
			const bool cut = TreeCutting::Cut(at + Math::Vector3(0.0f, 4.0f, 0.0f), Math::Vector3(0.0f, -1.0f, 0.0f), 6.0f);
			Logger::Warning("TREECUTTEST: cut {} {}", cutsDone + 1, cut ? "made" : "missed");
			cutsDone += cut ? 1 : 0;
			phaseTime = 0.0f;
			if (!cut)
			{
				// Something else (a branch) is on top of it: from the side instead
				const Math::Vector3 side = axis.Cross(Math::Vector3(0.0f, 1.0f, 0.0f)).GetNormal();
				const bool sideCut = TreeCutting::Cut(world.GetPosition() + side * 4.0f, side * -1.0f, 6.0f);
				cutsDone += sideCut ? 1 : 0;
				if (!sideCut)
				{
					cutsDone = 3; // Give up, the checks below report it
				}
			}
		}
		else
		{
			next();
		}
	}
	else if (phase == 5 && phaseTime > 1.0f)
	{
		const Pieces pieces = countPieces();
		check(pieces.Logs + pieces.Branches >= piecesBeforeCuts + 2, "cutting made new pieces (" + std::to_string(piecesBeforeCuts) + " -> " + std::to_string(pieces.Logs + pieces.Branches) + ")");
		check(std::fabs(pieces.DynamicMass - massBefore) < massBefore * 0.02f, "and kept the wood's mass (" + std::to_string(massBefore) + " -> " + std::to_string(pieces.DynamicMass) + " kg)");
		check(pieces.Logs >= 3, "the trunk is in pieces (" + std::to_string(pieces.Logs) + " logs)");
		check(!TreeCutting::CanCut(base + Math::Vector3(0.0f, 0.4f, -3.0f), Math::Vector3(0.0f, 0.0f, 1.0f), 5.0f), "the stump isn't cut again");
		if (pieces.LargestLog)
		{
			// Close to one end of the largest log, where it was cut from its neighbour: the saw gap shows
			const Math::Matrix& world = pieces.LargestLog->GetWorldMatrix();
			Math::Vector3 axis(world.data[1][0], world.data[1][1], world.data[1][2]);
			axis.Normalize();
			const Math::Vector3 end = world.GetPosition() + axis * (pieces.LargestLogLength * 0.5f);
			const Math::Vector3 side = axis.Cross(Math::Vector3(0.0f, 1.0f, 0.0f)).GetNormal();
			look(end + side * 1.3f + Math::Vector3(0.0f, 0.7f, 0.0f), end);
		}
		// The tree on a mesh component
		check(TreeCutting::Cut(meshTreeAt + Math::Vector3(0.0f, 1.2f, -3.0f), Math::Vector3(0.0f, 0.0f, 1.0f), 5.0f), "the mesh component's tree is felled");
		next();
	}
	else if (phase == 6 && phaseTime > 0.5f)
	{
		// The screenshot of the cut a few frames after the camera moved there (a capture right away showed the old view)
		static int shotFrames = 0;
		if (shotFrames == 0)
		{
			RequestScreenshot(IOManager::ExecutableDirectory / "treecut_cut.bmp");
		}
		if (++shotFrames < 4)
		{
			return;
		}
		check(!meshTree->IsActive(), "its object is switched off while the pieces fall");
		// Logs are grabbable: the lightest log of 1-4 m is picked up by a grabber on the camera
		float lightest = FLT_MAX;
		int logs = 0, grabbableLogs = 0;
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			auto piece = object->GetComponentOfType<TreePieceComponent>();
			if (!piece || !object->IsActive())
			{
				continue;
			}
			auto grabbable = object->GetComponentOfType<GrabbableComponent>();
			const bool log = object->GetName().find(" Log") != std::string::npos;
			if (log)
			{
				logs++;
				grabbableLogs += grabbable && grabbable->GetBody() && std::fabs(grabbable->GetMass() - piece->GetMass()) < piece->GetMass() * 0.01f ? 1 : 0;
				if (piece->GetLength() > 1.0f && piece->GetLength() < 4.0f && piece->GetMass() < lightest)
				{
					lightest = piece->GetMass();
					carried = object.get();
				}
			}
			else
			{
				check(grabbable == nullptr, object->GetName() + " has no Grabbable");
			}
		}
		check(logs > 0 && grabbableLogs == logs, "every log has a Grabbable with its body and mass (" + std::to_string(grabbableLogs) + " of " + std::to_string(logs) + ")");
		auto grabber = std::static_pointer_cast<GrabberComponent>(ComponentFactory::CreateComponent(camera, Component::Type::Grabber));
		grabber->GetSettings().BuiltInControls = false;
		grabber->GetSettings().MaxMass = 5000.0f;
		camera->AddComponent(grabber);
		grabber->Start();
		// Standing next to it, as a player would (the camera is the grabber's view)
		if (carried)
		{
			const Math::Vector3 at = carried->GetWorldMatrix().GetPosition();
			look(at + Math::Vector3(-1.8f, 1.4f, 0.0f), at);
		}
		check(carried && grabber->Grab(carried), "a log is picked up (" + std::to_string(lightest) + " kg)");
		next();
	}
	else if (phase == 7 && phaseTime <= 2.0f)
	{
		static float nextReport = 0.0f;
		if (phaseTime >= nextReport && carried && ObjectManager::GetInstance()->IsAlive(carried))
		{
			nextReport += 0.1f;
			auto grabber = camera->GetComponentOfType<GrabberComponent>();
			const Math::Vector3 p = carried->GetWorldMatrix().GetPosition() - base;
			const Math::Vector3 h = grabber->GetHoldPoint() - base;
			Logger::Warning("TREECUTTEST: {:.1f} s carried log at ({:.2f} {:.2f} {:.2f}), hold point ({:.2f} {:.2f} {:.2f}), holding {}", phaseTime, p.x, p.y, p.z, h.x, h.y, h.z, grabber->IsHolding());
		}
	}
	else if (phase == 7 && phaseTime > 2.0f)
	{
		auto grabber = camera->GetComponentOfType<GrabberComponent>();
		const float off = carried && ObjectManager::GetInstance()->IsAlive(carried) ? (carried->GetWorldMatrix().GetPosition() - grabber->GetHoldPoint()).Length() : 99.0f;
		check(grabber->IsHolding() && off < 1.5f, "and carried at the hold point (" + std::to_string(off) + " m off)");
		// Cutting the carried log drops it and makes two pieces
		const Math::Vector3 eye = camera->GetWorldMatrix().GetPosition();
		Math::Vector3 toLog = carried->GetWorldMatrix().GetPosition() - eye;
		const float distance = toLog.Length();
		toLog.Normalize();
		check(TreeCutting::Cut(eye, toLog, distance + 2.0f), "the carried log is cut");
		next();
	}
	else if (phase == 8 && phaseTime > 0.5f)
	{
		auto grabber = camera->GetComponentOfType<GrabberComponent>();
		check(!grabber->IsHolding() && !ObjectManager::GetInstance()->IsAlive(carried), "and the grabber let go of it");

		// A branch with nothing above or below it is cut: it comes off whole, a box dropped onto it falls through
		TreeCutting::GetSettings().BranchFadeDelay = 3.0f;
		TreeCutting::GetSettings().BranchFadeTime = 1.0f;
		const Math::Vector3 down(0.0f, -1.0f, 0.0f);
		int looseChecked = 0, looseOffered = 0;
		std::vector<GameObject*> snapshot;
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			snapshot.push_back(object.get());
			if (auto piece = object->GetComponentOfType<TreePieceComponent>(); piece && object->IsActive() && !piece->IsCutOff())
			{
				piecesBefore.push_back(object.get());
			}
		}
		for (GameObject* object : snapshot)
		{
			if (!ObjectManager::GetInstance()->IsAlive(object))
			{
				continue;
			}
			auto piece = object->GetComponentOfType<TreePieceComponent>();
			if (!piece || !object->IsActive() || piece->IsStump() || piece->IsCutOff() || object->GetName().find(" Branch") == std::string::npos)
			{
				continue;
			}
			const Math::Vector3 at = object->GetWorldMatrix().GetPosition();
			const Physics::RaycastHit above = Physics::Raycast(at + Math::Vector3(0.0f, 3.0f, 0.0f), down, 4.0f);
			if (above.gameObject != object)
			{
				continue;
			}
			// A loose branch (snapped off on landing) offers no cut, not even a reason
			if (!piece->IsAttached())
			{
				std::string reason;
				looseOffered += TreeCutting::CanCut(at + Math::Vector3(0.0f, 3.0f, 0.0f), down, 4.0f, nullptr, &reason) || !reason.empty() ? 1 : 0;
				looseChecked++;
				continue;
			}
			// Every attached branch reachable from above, so the pile thins out (rays pass through cut branches)
			if (TreeCutting::Cut(at + Math::Vector3(0.0f, 3.0f, 0.0f), down, 4.0f) && piece->IsCutOff())
			{
				cutBranches.push_back(object);
				cutBranch = cutBranch ? cutBranch : object;
			}
		}
		check(cutBranch != nullptr, std::to_string(cutBranches.size()) + " attached branches are cut off");
		check(looseChecked > 0 && looseOffered == 0, "loose branches offer no cut (" + std::to_string(looseChecked) + " checked, " + std::to_string(looseOffered) + " offered)");
		if (cutBranch)
		{
			const Math::Vector3 at = cutBranch->GetWorldMatrix().GetPosition();
			std::string reason;
			const bool again = TreeCutting::CanCut(at + Math::Vector3(0.0f, 3.0f, 0.0f), down, 4.0f, nullptr, &reason);
			const Physics::RaycastHit hit = Physics::Raycast(at + Math::Vector3(0.0f, 3.0f, 0.0f), down, 4.0f);
			check(hit.gameObject != cutBranch && !(again && hit.gameObject == cutBranch), "a cut off branch can't be cut again (rays pass through it)");
		}
		if (cutBranch)
		{
			auto piece = cutBranch->GetComponentOfType<TreePieceComponent>();
			check(!piece->IsAttached(), "and its joint let go");
		}
		next();
	}
	else if (phase == 9 && phaseTime > 1.0f)
	{
		const Pieces pieces = countPieces();
		// Branches come off whole: no piece is split or gone (earlier cut off ones fade on their own and don't count)
		int gone = 0, added = 0;
		for (GameObject* object : piecesBefore)
		{
			gone += ObjectManager::GetInstance()->IsAlive(object) && object->IsActive() ? 0 : 1;
		}
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			if (object->GetComponentOfType<TreePieceComponent>() && object->IsActive() && std::find(piecesBefore.begin(), piecesBefore.end(), object.get()) == piecesBefore.end()
				&& !object->GetComponentOfType<TreePieceComponent>()->IsCutOff())
			{
				added++;
			}
		}
		check(gone == 0 && added == 0, "the branches came off whole, not in two (" + std::to_string(gone) + " pieces gone, " + std::to_string(added) + " new)");
		// Once it has settled: a box dropped onto the middle of its wood (on its axis), where rays (which pass through
		// the cut branch) find nothing but the ground under the box's corners
		bool clear = false;
		for (GameObject* candidate : cutBranches)
		{
			const Math::Vector3 at = candidate->GetWorldMatrix().GetPosition();
			boxStart = at + Math::Vector3(0.0f, 0.6f, 0.0f);
			clear = true;
			for (const Math::Vector3& corner : { Math::Vector3(0.0f, 0.0f, 0.0f), Math::Vector3(0.15f, 0.0f, 0.15f), Math::Vector3(-0.15f, 0.0f, 0.15f), Math::Vector3(0.15f, 0.0f, -0.15f), Math::Vector3(-0.15f, 0.0f, -0.15f) })
			{
				const Physics::RaycastHit hit = Physics::Raycast(boxStart + corner, Math::Vector3(0.0f, -1.0f, 0.0f), 4.0f);
				clear = clear && hit.gameObject && hit.gameObject->GetComponentOfType<TerrainComponent>();
			}
			if (clear)
			{
				cutBranch = candidate;
				break;
			}
		}
		check(clear, "a cut branch with only the ground under it");
		if (cutBranch)
		{
			const Math::Vector3 at = cutBranch->GetWorldMatrix().GetPosition();
			check(at.y - base.y < 3.0f, "it fell (its middle at " + std::to_string(at.y - base.y) + " m)");
			box = ObjectManager::GetInstance()->CreateObject("TreeCutTest Box");
			auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(box, Component::Type::Mesh));
			mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
			mesh->SetPhysicsType(1); // Dynamic
			mesh->SetMass(20.0f);
			box->AddComponent(mesh);
			Math::Matrix world = Math::Matrix::MakeScale(Math::Vector3(0.15f, 0.15f, 0.15f));
			world.SetPosition(boxStart);
			box->SetWorldMatrix(world);
			mesh->Start();
		}
		next();
	}
	else if (phase == 10 && phaseTime > 1.0f)
	{
		if (cutBranch && box)
		{
			const Math::Vector3 b = box->GetWorldMatrix().GetPosition();
			const float sideways = std::sqrt((b.x - boxStart.x) * (b.x - boxStart.x) + (b.z - boxStart.z) * (b.z - boxStart.z));
			check(b.y - base.y < 0.2f && sideways < 0.1f, "a box dropped onto it falls through to the ground (y " + std::to_string(b.y - base.y) + ", moved " + std::to_string(sideways) + " m sideways)");
			const Math::Vector3 at = cutBranch->GetWorldMatrix().GetPosition();
			const Physics::RaycastHit hit = Physics::Raycast(at + Math::Vector3(0.0f, 3.0f, 0.0f), Math::Vector3(0.0f, -1.0f, 0.0f), 4.0f);
			check(hit.gameObject != cutBranch, "game ray casts pass through it");
			check(at.y - base.y > -0.5f, "and it still lies on the ground, not through it (y " + std::to_string(at.y - base.y) + ")");
			check(ObjectManager::GetInstance()->IsAlive(cutBranch), "before it fades");
		}
		next();
	}
	else if (phase == 11 && phaseTime > 2.2f)
	{
		check(!cutBranch || !ObjectManager::GetInstance()->IsAlive(cutBranch), "it faded and was removed");
		TreeCutting::GetSettings() = TreeCutting::Settings();

		// A 15 degree ramp (falling towards +x) with the tree standing on it, felled along the slope (towards +z) so
		// the trunk lies across it, the way a log rolls
		GameObject* ramp = ObjectManager::GetInstance()->CreateObject("TreeCutTest Ramp");
		auto rampMesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(ramp, Component::Type::Mesh));
		rampMesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
		rampMesh->SetPhysicsType(0);
		ramp->AddComponent(rampMesh);
		Math::Matrix rampWorld = Math::Matrix::MakeScale(Math::Vector3(14.0f, 0.5f, 14.0f)) * Math::Matrix::MakeRotationZ(Math::ConvertToRadians(-rampAngle));
		rampWorld.SetPosition(rampCenter);
		ramp->SetWorldMatrix(rampWorld);
		rampMesh->Start();
		slopeTree = ObjectManager::GetInstance()->CreateObject("TreeCutTest Slope Tree");
		auto treeMesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(slopeTree, Component::Type::Mesh));
		treeMesh->SetMesh(model);
		treeMesh->SetPhysicsType(0);
		slopeTree->AddComponent(treeMesh);
		Math::Matrix treeWorld = Math::Matrix::MakeScale(Math::Vector3(0.8f, 0.8f, 0.8f));
		treeWorld.SetPosition(rampCenter + Math::Vector3(0.0f, 0.5f / std::cos(Math::ConvertToRadians(rampAngle)) - 0.1f, -4.0f));
		slopeTree->SetWorldMatrix(treeWorld);
		treeMesh->Start();
		next();
	}
	else if (phase == 12 && phaseTime > 0.5f)
	{
		const Math::Vector3 at = slopeTree->GetWorldMatrix().GetPosition();
		check(TreeCutting::Cut(at + Math::Vector3(0.0f, 1.2f, -3.0f), Math::Vector3(0.0f, 0.0f, 1.0f), 5.0f), "the tree on the ramp is felled");
		next();
	}
	else if (phase == 13 && phaseTime > 7.0f)
	{
		// Its trunk: the log nearest the ramp. A branchless stretch near its base is cut out, 1.2 m long
		GameObject* trunk = nullptr;
		float nearest = FLT_MAX;
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			if (object->IsActive() && object->GetName().find(" Log") != std::string::npos)
			{
				const float distance = (object->GetWorldMatrix().GetPosition() - rampCenter).Length();
				if (distance < nearest)
				{
					nearest = distance;
					trunk = object.get();
				}
			}
		}
		check(trunk != nullptr && nearest < 15.0f, "its trunk lies on the ramp");
		if (trunk)
		{
			auto piece = trunk->GetComponentOfType<TreePieceComponent>();
			const Math::Matrix& world = trunk->GetWorldMatrix();
			Math::Vector3 axis(world.data[1][0], world.data[1][1], world.data[1][2]);
			axis.Normalize();
			const Math::Vector3 bottom = world.GetPosition() - axis * (piece->GetLength() * 0.5f);
			const Math::Vector3 down(0.0f, -1.0f, 0.0f);
			const bool first = TreeCutting::Cut(bottom + axis * 2.6f + Math::Vector3(0.0f, 3.0f, 0.0f), down, 6.0f);
			const bool second = TreeCutting::Cut(bottom + axis * 1.4f + Math::Vector3(0.0f, 3.0f, 0.0f), down, 6.0f);
			check(first && second, "a 1.2 m log is cut out of it");
			slopeLogStart = bottom + axis * 2.0f;
		}
		next();
	}
	else if (phase == 14 && phaseTime > 0.3f)
	{
		float nearest = FLT_MAX;
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			if (object->IsActive() && object->GetName().find(" Log") != std::string::npos)
			{
				const float distance = (object->GetWorldMatrix().GetPosition() - slopeLogStart).Length();
				if (distance < nearest)
				{
					nearest = distance;
					slopeLog = object.get();
				}
			}
		}
		if (slopeLog)
		{
			// Laid across the ramp (along z, the ramp falls along x), a little above it, away from the felled tree
			Math::Matrix across;
			const Math::Vector3 rows[3] = { Math::Vector3(1.0f, 0.0f, 0.0f), Math::Vector3(0.0f, 0.0f, 1.0f), Math::Vector3(0.0f, -1.0f, 0.0f) };
			for (int r = 0; r < 3; r++)
			{
				across.data[r][0] = rows[r].x; across.data[r][1] = rows[r].y; across.data[r][2] = rows[r].z; across.data[r][3] = 0.0f;
			}
			across.SetPosition(rampCenter + Math::Vector3(0.0f, 0.5f / std::cos(Math::ConvertToRadians(rampAngle)) + 0.6f, -10.0f));
			slopeLog->GetComponentOfType<TreePieceComponent>()->SetPose(across);
			next();
			return;
		}
		next();
	}
	else if (phase == 15 && phaseTime > 0.6f)
	{
		if (slopeLog)
		{
			slopeLogStart = slopeLog->GetWorldMatrix().GetPosition();
			Logger::Warning("TREECUTTEST: the short log is {:.2f} m long, {:.0f} kg", slopeLog->GetComponentOfType<TreePieceComponent>()->GetLength(),
				slopeLog->GetComponentOfType<TreePieceComponent>()->GetMass());
			look(slopeLogStart + Math::Vector3(-2.0f, 3.0f, -6.0f), slopeLogStart);
		}
		next();
	}
	else if (phase == 16 && phaseTime > 5.0f)
	{
		const float moved = slopeLog && ObjectManager::GetInstance()->IsAlive(slopeLog) ? (slopeLog->GetWorldMatrix().GetPosition() - slopeLogStart).Length() : 99.0f;
		check(moved < 1.0f, "on the 15 degree ramp it doesn't roll away (moved " + std::to_string(moved) + " m in 5 s)");
		RequestScreenshot(IOManager::ExecutableDirectory / "treecut_slope.bmp");
		next();
	}
	else if (phase == 17 && phaseTime > 0.2f)
	{
		// The player's case on the biggest tree Huge paints (scale 1.1): felled close to the root, a cut 1.5 m up, that
		// piece halved. The half by the root is far too heavy for the player's grabber (Max Mass 80 kg), and the prompt checks
		// tell why it can't be lifted or cut where aimed
		bigTree = ObjectManager::GetInstance()->CreateObject("TreeCutTest Big Tree");
		auto treeMesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(bigTree, Component::Type::Mesh));
		treeMesh->SetMesh(model);
		treeMesh->SetPhysicsType(0);
		bigTree->AddComponent(treeMesh);
		Math::Matrix world = Math::Matrix::MakeScale(Math::Vector3(1.1f, 1.1f, 1.1f));
		world.SetPosition(base + Math::Vector3(20.0f, -0.15f, -24.0f));
		bigTree->SetWorldMatrix(world);
		treeMesh->Start();
		next();
	}
	else if (phase == 18 && phaseTime > 0.5f)
	{
		const Math::Vector3 at = bigTree->GetWorldMatrix().GetPosition();
		check(TreeCutting::Cut(at + Math::Vector3(0.0f, 0.6f, -3.0f), Math::Vector3(0.0f, 0.0f, 1.0f), 5.0f), "a scale 1.1 tree is felled close to the root");
		next();
	}
	auto nearestLog = [](const Math::Vector3& point)
	{
		GameObject* best = nullptr;
		float nearest = FLT_MAX;
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			if (object->IsActive() && object->GetName().find(" Log") != std::string::npos)
			{
				const float distance = (object->GetWorldMatrix().GetPosition() - point).Length();
				if (distance < nearest)
				{
					nearest = distance;
					best = object.get();
				}
			}
		}
		return best;
	};
	if (phase == 19 && phaseTime > 7.0f)
	{
		GameObject* trunk = nearestLog(bigTree->GetWorldMatrix().GetPosition() + Math::Vector3(0.0f, 0.0f, 7.0f));
		if (trunk)
		{
			const Math::Matrix& world = trunk->GetWorldMatrix();
			bigAxis = Math::Vector3(world.data[1][0], world.data[1][1], world.data[1][2]);
			bigAxis.Normalize();
			bigBottom = world.GetPosition() - bigAxis * (trunk->GetComponentOfType<TreePieceComponent>()->GetLength() * 0.5f);
			check(TreeCutting::Cut(bigBottom + bigAxis * 1.5f + Math::Vector3(0.0f, 3.0f, 0.0f), Math::Vector3(0.0f, -1.0f, 0.0f), 6.0f), "cut 1.5 m up");
		}
		next();
	}
	else if (phase == 20 && phaseTime > 0.5f)
	{
		GameObject* piece = nearestLog(bigBottom + bigAxis * 0.75f);
		const Math::Vector3 middle = piece ? piece->GetWorldMatrix().GetPosition() : bigBottom;
		check(piece && TreeCutting::Cut(middle + Math::Vector3(0.0f, 3.0f, 0.0f), Math::Vector3(0.0f, -1.0f, 0.0f), 6.0f), "that 1.5 m piece is cut in half");
		next();
	}
	else if (phase == 21 && phaseTime > 0.5f)
	{
		rootPiece = nearestLog(bigBottom + bigAxis * 0.375f);
		auto grabber = camera->GetComponentOfType<GrabberComponent>();
		grabber->GetSettings().MaxMass = 80.0f;
		grabber->GetSettings().MaxForce = 900.0f;
		if (rootPiece)
		{
			auto piece = rootPiece->GetComponentOfType<TreePieceComponent>();
			Logger::Warning("TREECUTTEST: the half by the root is {:.2f} m long, {:.0f} kg", piece->GetLength(), piece->GetMass());
			const Math::Vector3 at = rootPiece->GetWorldMatrix().GetPosition();
			look(at + Math::Vector3(-1.8f, 1.4f, 0.0f), at);
			check(!grabber->CanGrab(rootPiece) && grabber->CanDrag(rootPiece), "the player's grabber (80 kg) can't lift it, only drag it (CanGrab / CanDrag for the prompt)");
			// Cut prompts: near its end it says why not, in its middle it can be cut
			Math::Vector3 axis(rootPiece->GetWorldMatrix().data[1][0], rootPiece->GetWorldMatrix().data[1][1], rootPiece->GetWorldMatrix().data[1][2]);
			axis.Normalize();
			const Math::Vector3 down(0.0f, -1.0f, 0.0f);
			std::string reason;
			const bool nearEnd = TreeCutting::CanCut(at + axis * (piece->GetLength() * 0.5f - 0.1f) + Math::Vector3(0.0f, 3.0f, 0.0f), down, 6.0f, nullptr, &reason);
			check(!nearEnd && reason == "Too close to the end to cut", "aimed near its end: \"" + reason + "\"");
			const bool middle = TreeCutting::CanCut(at + Math::Vector3(0.0f, 3.0f, 0.0f), down, 6.0f, nullptr, &reason);
			check(middle && reason.empty(), "aimed at its middle it can be cut, no reason");
			const Math::Vector3 stumpAt = bigTree->GetWorldMatrix().GetPosition();
			const bool stump = TreeCutting::CanCut(stumpAt + Math::Vector3(0.0f, 0.3f, -2.0f), Math::Vector3(0.0f, 0.0f, 1.0f), 4.0f, nullptr, &reason);
			check(!stump && reason == "A stump can't be cut", "aimed at the stump: \"" + reason + "\"");
			const bool ground = TreeCutting::CanCut(stumpAt + Math::Vector3(3.0f, 2.0f, -3.0f), down, 4.0f, nullptr, &reason);
			check(!ground && reason.empty(), "aimed at bare ground: no prompt at all");
		}
		else
		{
			check(false, "the half by the root is found");
		}
		next();
	}
	else if (phase == 22 && phaseTime > 0.5f)
	{
		// Dragged by the aimed point: the camera walks backwards 1.5 m (0.6 m/s), the 285 kg piece follows
		auto grabber = camera->GetComponentOfType<GrabberComponent>();
		check(!grabber->IsHolding(), "nothing is held before");
		dragStart = rootPiece->GetWorldMatrix().GetPosition();
		dragFrom = dragStart + Math::Vector3(-1.8f, 1.4f, 0.0f);
		dragFront = (dragStart - dragFrom).GetNormal();
		look(dragFrom, dragFrom + dragFront);
		check(grabber->Grab() && grabber->IsDragging() && grabber->GetHeldObject() == rootPiece, "grabbing it starts a drag");
		check(grabber->GetMoveSpeedFactor() < 0.5f, "dragging slows the walk (factor " + std::to_string(grabber->GetMoveSpeedFactor()) + ")");
		next();
	}
	else if (phase == 23)
	{
		auto grabber = camera->GetComponentOfType<GrabberComponent>();
		const Math::Vector3 from = dragFrom + Math::Vector3(-0.6f, 0.0f, 0.0f) * std::min(phaseTime, 2.5f);
		look(from, from + dragFront);
		static float maxStrain = 0.0f;
		maxStrain = std::max(maxStrain, grabber->GetStrain());
		if (phaseTime > 3.5f)
		{
			const float moved = (rootPiece->GetWorldMatrix().GetPosition() - dragStart).Length();
			check(grabber->IsDragging() && moved > 0.8f, "it is dragged along (moved " + std::to_string(moved) + " m, strain up to " + std::to_string(maxStrain) + ")");
			grabber->Release();
			check(grabber->GetMoveSpeedFactor() == 1.0f, "let go, the walk is back to full speed");
			// The rest of the trunk with its branches is far too heavy: the drag spring lets go
			heavyLog = nearestLog(bigBottom + bigAxis * 6.0f);
			if (heavyLog)
			{
				const Math::Vector3 at = heavyLog->GetWorldMatrix().GetPosition();
				dragFrom = at + Math::Vector3(-1.8f, 1.4f, 0.0f);
				dragFront = (at - dragFrom).GetNormal();
				look(dragFrom, dragFrom + dragFront);
				Logger::Warning("TREECUTTEST: the trunk top weighs {:.0f} kg", heavyLog->GetComponentOfType<TreePieceComponent>()->GetMass());
				check(grabber->Grab(heavyLog) && grabber->IsDragging(), "the trunk top can be tried");
			}
			next();
		}
	}
	else if (phase == 24)
	{
		auto grabber = camera->GetComponentOfType<GrabberComponent>();
		const Math::Vector3 from = dragFrom + Math::Vector3(-0.6f, 0.0f, 0.0f) * std::min(phaseTime, 3.0f);
		look(from, from + dragFront);
		static float firstStrain = -1.0f;
		if (grabber->IsHolding() && firstStrain < 0.0f)
		{
			firstStrain = grabber->GetStrain();
		}
		if (!grabber->IsHolding() || phaseTime > 4.0f)
		{
			check(firstStrain >= 0.0f && firstStrain < 0.2f, "the drag starts slack (strain " + std::to_string(firstStrain) + ")");
			check(!grabber->IsHolding() && grabber->GetTimeSinceDragBreak() < 1.0f && phaseTime > 0.5f, "too heavy: the drag lets go once walking away pulls on it (after " + std::to_string(phaseTime) + " s)");
			StopSimulation();
			next();
		}
	}
	else if (phase == 25)
	{
		static int wait = 0;
		if (++wait == 10)
		{
			const Pieces pieces = countPieces();
			check(pieces.Stumps + pieces.Logs + pieces.Branches == 0, "stopping the game removes every piece");
			check(painted() == paintedBefore, "and puts the painted tree back");
			check(meshTree->IsActive(), "and the mesh tree");
			Logger::Warning(failures == 0 ? "TREECUTTEST RESULT: ALL PASSED" : "TREECUTTEST RESULT: {} FAILED", failures);
			PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
		}
	}
	if (frame > 30 && phase < 25 && phaseTime > 30.0f)
	{
		check(false, "phase " + std::to_string(phase) + " timed out");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
}
