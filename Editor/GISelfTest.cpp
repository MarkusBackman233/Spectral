#include "LevelBuilder.h"
#include "Editor.h"
#include "EditorUtils.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "LightComponent.h"
#include "GIVolumeComponent.h"
#include "ReflectionProbeComponent.h"
#include "IOManager.h"
#include "RenderManager.h"
#include "DeviceResources.h"
#include "Logger.h"
#include "src/IMGUI/imgui.h"
#include <functional>
#include <fstream>

// "-gitest": builds rooms that are hard for the GI volume (thin walls and floors, probes on or under the floor, rooms on
// stilts, light next door...), bakes each, saves gitest_<scene>.bmp next to the executable. Dark scenes must stay dark,
// the rest are for looking at. "-gitestscene <name>" runs a single scene. Closes the editor after
void LevelBuilder::UpdateGISelfTest()
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-gitest") != IOManager::LaunchArguments.end();
	if (!enabled)
	{
		return;
	}

	struct TestScene
	{
		const char* Name;
		bool ExpectDark;	// nothing lights the room the camera is in
		std::function<void()> Build;
	};

	// Far from the level so nothing in it is part of the test
	static const Math::Vector3 base(3000.0f, 0.0f, 3000.0f);
	const auto box = [this](const Math::Vector3& min, const Math::Vector3& max)
	{
		m_shape = Brush::Shape::Block;
		m_shapeSettings.Facing = 0;
		m_drawStart = Math::Vector3(base.x + min.x, base.y + min.y, base.z + min.z);
		m_drawEnd = Math::Vector3(base.x + max.x, base.y + min.y, base.z + max.z);
		CreateBrushObject("GITest Brush", BuildShapeSolids(max.y - min.y));
	};
	const auto ground = [&]() { box(Math::Vector3(-25.0f, -0.5f, -25.0f), Math::Vector3(25.0f, 0.0f, 25.0f)); };
	// Four walls and an optional roof around [min, max] (the inside), walls of the given thickness
	const auto room = [&](const Math::Vector3& min, const Math::Vector3& max, float thickness, bool roof)
	{
		box(Math::Vector3(min.x - thickness, min.y, min.z - thickness), Math::Vector3(max.x + thickness, max.y, min.z));
		box(Math::Vector3(min.x - thickness, min.y, max.z), Math::Vector3(max.x + thickness, max.y, max.z + thickness));
		box(Math::Vector3(min.x - thickness, min.y, min.z), Math::Vector3(min.x, max.y, max.z));
		box(Math::Vector3(max.x, min.y, min.z), Math::Vector3(max.x + thickness, max.y, max.z));
		if (roof)
		{
			box(Math::Vector3(min.x - thickness, max.y, min.z - thickness), Math::Vector3(max.x + thickness, max.y + thickness, max.z + thickness));
		}
	};
	const auto lamp = [&](const Math::Vector3& position, float attenuation)
	{
		GameObject* object = ObjectManager::GetInstance()->CreateObject("GITest Lamp");
		object->SetPosition(base + position);
		auto light = std::static_pointer_cast<LightComponent>(ComponentFactory::CreateComponent(object, Component::Type::Light));
		light->SetAttenuation(attenuation);
		light->SetColor(255, 170, 90);
		object->AddComponent(light);
	};
	const auto volume = [&](const Math::Vector3& center, const Math::Vector3& size, float spacing, int rays = 2048)
	{
		GameObject* object = ObjectManager::GetInstance()->CreateObject("GITest Volume");
		object->SetPosition(base + center);
		auto component = std::static_pointer_cast<GIVolumeComponent>(ComponentFactory::CreateComponent(object, Component::Type::GIVolume));
		component->SetSize(size);
		component->SetSpacing(spacing);
		component->SetRaysPerProbe(rays);
		object->AddComponent(component);
	};
	const auto reflectionProbe = [&](const Math::Vector3& position, const Math::Vector3& size)
	{
		GameObject* object = ObjectManager::GetInstance()->CreateObject("GITest Reflection Probe");
		object->SetPosition(base + position);
		auto component = std::static_pointer_cast<ReflectionProbeComponent>(ComponentFactory::CreateComponent(object, Component::Type::ReflectionProbe));
		component->SetSize(size);
		object->AddComponent(component);
	};
	const auto camera = [&](const Math::Vector3& eye, const Math::Vector3& target)
	{
		Editor::GetInstance()->GetEditorCameraController()->LookAt(base + eye, base + target);
	};

	// Rebuilt every frame: the scenes capture the helpers above, which only live for this call
	const std::vector<TestScene> scenes = {
		{ "closed_room", true, [&]() {
			ground();
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, true);
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(10, 4, 10), 1.0f);
			camera(Math::Vector3(-3.5f, 1.6f, -3.5f), Math::Vector3(2, 0.8f, 2));
		} },
		{ "closed_room_coarse", true, [&]() {
			ground();
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, true);
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(10, 4, 10), 1.5f);
			camera(Math::Vector3(-3.5f, 1.6f, -3.5f), Math::Vector3(2, 0.8f, 2));
		} },
		{ "neighbor_rooms", true, [&]() {
			ground();
			room(Math::Vector3(-6, 0, -4), Math::Vector3(-0.125f, 3, 4), 0.25f, true);
			room(Math::Vector3(0.125f, 0, -4), Math::Vector3(6, 3, 4), 0.25f, true);
			lamp(Math::Vector3(3, 2.2f, 0), 20.0f);
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(14, 4, 10), 1.0f);
			camera(Math::Vector3(-5.5f, 1.6f, -3.5f), Math::Vector3(-0.5f, 1.0f, 2));
		} },
		{ "two_story", true, [&]() {
			ground();
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, true);
			room(Math::Vector3(-4, 3.25f, -4), Math::Vector3(4, 6.25f, 4), 0.25f, true);
			lamp(Math::Vector3(0, 1.5f, 0), 20.0f);
			volume(Math::Vector3(0, 3.25f, 0), Math::Vector3(10, 8, 10), 1.0f);
			camera(Math::Vector3(-3.5f, 4.9f, -3.5f), Math::Vector3(2, 3.4f, 2));
		} },
		{ "raised_floor", true, [&]() {
			ground();
			// A closed room on stilts, open sunlit air under its floor
			box(Math::Vector3(-4.25f, 1.5f, -4.25f), Math::Vector3(4.25f, 1.75f, 4.25f));
			room(Math::Vector3(-4, 1.75f, -4), Math::Vector3(4, 4.75f, 4), 0.25f, true);
			for (float x : { -4.0f, 3.5f }) for (float z : { -4.0f, 3.5f }) box(Math::Vector3(x, 0, z), Math::Vector3(x + 0.5f, 1.5f, z + 0.5f));
			volume(Math::Vector3(0, 2.5f, 0), Math::Vector3(10, 6, 10), 1.0f);
			camera(Math::Vector3(-3.5f, 3.4f, -3.5f), Math::Vector3(2, 1.9f, 2));
		} },
		{ "grid_on_floor", true, [&]() {
			ground();
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, true);
			// Probes exactly on the floor surface, the ceiling and the walls
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(8, 3, 8), 1.0f);
			camera(Math::Vector3(-3.5f, 1.6f, -3.5f), Math::Vector3(2, 0.8f, 2));
		} },
		{ "skylight_room", false, [&]() {
			ground();
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, false);
			// Roof with a 2 x 2 m opening in the middle
			box(Math::Vector3(-4.25f, 3, -4.25f), Math::Vector3(-1, 3.25f, 4.25f));
			box(Math::Vector3(1, 3, -4.25f), Math::Vector3(4.25f, 3.25f, 4.25f));
			box(Math::Vector3(-1, 3, -4.25f), Math::Vector3(1, 3.25f, -1));
			box(Math::Vector3(-1, 3, 1), Math::Vector3(1, 3.25f, 4.25f));
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(10, 4, 10), 1.0f);
			camera(Math::Vector3(-3.5f, 1.6f, -3.5f), Math::Vector3(2, 0.8f, 2));
		} },
		// The fewest and the most rays per probe: few must not leak, many must still fit a frame
		{ "closed_room_256_rays", true, [&]() {
			ground();
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, true);
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(10, 4, 10), 1.0f, IrradianceVolumeManager::MinRaysPerProbe);
			camera(Math::Vector3(-3.5f, 1.6f, -3.5f), Math::Vector3(2, 0.8f, 2));
		} },
		{ "skylight_room_8192_rays", false, [&]() {
			ground();
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, false);
			box(Math::Vector3(-4.25f, 3, -4.25f), Math::Vector3(-1, 3.25f, 4.25f));
			box(Math::Vector3(1, 3, -4.25f), Math::Vector3(4.25f, 3.25f, 4.25f));
			box(Math::Vector3(-1, 3, -4.25f), Math::Vector3(1, 3.25f, -1));
			box(Math::Vector3(-1, 3, 1), Math::Vector3(1, 3.25f, 4.25f));
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(10, 4, 10), 1.0f, IrradianceVolumeManager::MaxRaysPerProbe);
			camera(Math::Vector3(-3.5f, 1.6f, -3.5f), Math::Vector3(2, 0.8f, 2));
		} },
		{ "outdoor_wall", false, [&]() {
			ground();
			box(Math::Vector3(-6, 0, -0.25f), Math::Vector3(6, 5, 0.25f));
			box(Math::Vector3(-0.25f, 0, -6), Math::Vector3(0.25f, 5, 6));
			volume(Math::Vector3(0, 3, 0), Math::Vector3(20, 6, 20), 1.5f);
			camera(Math::Vector3(-9, 4, -9), Math::Vector3(0, 0.5f, 0));
		} },
		{ "corridors", true, [&]() {
			ground();
			// Two parallel corridors with a shared 0.25 m wall, a lamp at the far end of the first one
			room(Math::Vector3(-8, 0, -1.25f), Math::Vector3(8, 3, -0.125f), 0.25f, true);
			room(Math::Vector3(-8, 0, 0.125f), Math::Vector3(8, 3, 1.25f), 0.25f, true);
			lamp(Math::Vector3(7, 2, -0.7f), 20.0f);
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(18, 4, 4), 1.0f);
			camera(Math::Vector3(-7.5f, 1.6f, 0.7f), Math::Vector3(8, 1.2f, 0.4f));
		} },
		{ "thin_ceiling_coarse", true, [&]() {
			// 0.25 m walls and ceiling with 1.5 m spacing and a thin floor, nothing around it. Probes inside the walls
			// and the ceiling are pushed out of them, the sunlit ones end up 0.2 m from the room's surfaces
			// (the layout of a user's scene, off center so the probes line up with the ceiling the same way)
			box(Math::Vector3(5.5f, -0.25f, -6.5f), Math::Vector3(25.5f, 0, 4.5f));
			room(Math::Vector3(5.625f, 0, -6.375f), Math::Vector3(25.375f, 3, 4.375f), 0.25f, true);
			volume(Math::Vector3(18.136f, 1.573f, -2.43f), Math::Vector3(33.3f, 10.9f, 20), 1.5f);
			camera(Math::Vector3(7, 1.7f, 4), Math::Vector3(24, 0.8f, -5));
		} },
		{ "doorway", false, [&]() {
			// Two closed rooms joined by a 1 m doorway, the lamp's bounce reaches through the door
			ground();
			room(Math::Vector3(-6, 0, -4), Math::Vector3(6, 3, 4), 0.25f, true);
			box(Math::Vector3(-0.125f, 0, -4), Math::Vector3(0.125f, 3, -0.5f));
			box(Math::Vector3(-0.125f, 0, 0.5f), Math::Vector3(0.125f, 3, 4));
			box(Math::Vector3(-0.125f, 2.2f, -0.5f), Math::Vector3(0.125f, 3, 0.5f));
			lamp(Math::Vector3(3, 2.2f, 0), 20.0f);
			volume(Math::Vector3(0, 1.5f, 0), Math::Vector3(14, 4, 10), 1.0f);
			// Baked again after the volume, rebaking must not add up their light
			reflectionProbe(Math::Vector3(-3, 1.5f, 0), Math::Vector3(6, 3, 8));
			reflectionProbe(Math::Vector3(3, 1.5f, 0), Math::Vector3(6, 3, 8));
			camera(Math::Vector3(5.5f, 1.6f, 3.5f), Math::Vector3(0, 1.0f, -2));
		} },
		// A volume far over the old 16384 probe limit at 1 m (a full grid would be 121 x 25 x 121): the sparse grid
		// keeps 1 m near the ground and the buildings and coarse cells in the air above them
		{ "large_level", false, [&]() {
			box(Math::Vector3(-60, -0.5f, -60), Math::Vector3(60, 0, 60));
			room(Math::Vector3(-30, 0, -10), Math::Vector3(-18, 4, 0), 0.25f, true);
			box(Math::Vector3(-24.5f, 0, -0.25f), Math::Vector3(-23.5f, 2.2f, 0.25f));
			room(Math::Vector3(10, 0, 10), Math::Vector3(22, 8, 22), 0.5f, false);
			box(Math::Vector3(-5, 0, 20), Math::Vector3(5, 12, 24));
			// A platform high in the air, coarse cells around it must not light its underside like the open sky
			box(Math::Vector3(-8, 14, -30), Math::Vector3(8, 14.5f, -18));
			lamp(Math::Vector3(-24, 2.5f, -5), 20.0f);
			volume(Math::Vector3(0, 11, 0), Math::Vector3(120, 22, 120), 1.0f);
			camera(Math::Vector3(-10, 6, 30), Math::Vector3(-5, 4, -15));
		} },
		{ "large_closed_room", true, [&]() {
			// The closed room of the first test in the middle of a large volume: coarse cells outside it must not leak in
			box(Math::Vector3(-60, -0.5f, -60), Math::Vector3(60, 0, 60));
			room(Math::Vector3(-4, 0, -4), Math::Vector3(4, 3, 4), 0.25f, true);
			box(Math::Vector3(20, 0, 20), Math::Vector3(30, 10, 30));
			volume(Math::Vector3(0, 11, 0), Math::Vector3(120, 22, 120), 1.0f);
			camera(Math::Vector3(-3.5f, 1.6f, -3.5f), Math::Vector3(2, 0.8f, 2));
		} },
	};

	static int frame = 0;
	static size_t sceneIndex = 0;
	static int sceneFrame = 0;
	static int settledFrames = 0;
	frame++;

	if (frame > 20)
	{
		ImGui::SetWindowPos("Viewport", ImVec2(420.0f, 60.0f));
		ImGui::SetWindowSize("Viewport", ImVec2(1480.0f, 960.0f));
		ImGui::SetWindowFocus("Viewport");
	}
	if (frame < 30)
	{
		return;
	}

	const auto clear = []()
	{
		for (GameObject* object : ObjectManager::GetInstance()->FindGameObjectsWithPrefix("GITest"))
		{
			if (ObjectManager::GetInstance()->IsAlive(object)) ObjectManager::GetInstance()->Destroy(object);
		}
	};

	// "-gitestscene <name>" runs only that scene
	static const std::string onlyScene = []()
	{
		const auto& arguments = IOManager::LaunchArguments;
		const auto found = std::find(arguments.begin(), arguments.end(), "-gitestscene");
		return found != arguments.end() && found + 1 != arguments.end() ? *(found + 1) : std::string();
	}();
	while (!onlyScene.empty() && sceneIndex < scenes.size() && onlyScene != scenes[sceneIndex].Name)
	{
		sceneIndex++;
	}
	if (sceneIndex >= scenes.size())
	{
		clear();
		Logger::Info("GITEST RESULT: DONE");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
		return;
	}

	const TestScene& scene = scenes[sceneIndex];
	sceneFrame++;
	if (sceneFrame == 1)
	{
		// The test rooms must not replace or use the project scene's baked GI
		RenderManager::GetInstance()->GetIrradianceVolumeManager()->SetUseBakedFiles(false);
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(nullptr);
		m_surface = "TemplateGrid_albedo.bmp";
		m_textureSize = 1.0f;
		scene.Build();
		settledFrames = 0;
		Logger::Info("GITEST scene {}", scene.Name);
		return;
	}

	// Wait for the bake, then a few frames for SSR and SSAO to settle
	const IrradianceVolumeManager* volumes = RenderManager::GetInstance()->GetIrradianceVolumeManager();
	if (sceneFrame < 20 || volumes->IsBaking() || RenderManager::GetInstance()->GetReflectionProbeManager()->IsBaking())
	{
		return;
	}
	if (++settledFrames < 30)
	{
		return;
	}

	// Baking the same scene again must give the same light. Lit scenes with bounced light are baked three times
	{
		static std::vector<Math::Vector3> means;
		const bool rebake = std::string(scene.Name) == "doorway" || std::string(scene.Name) == "skylight_room" || std::string(scene.Name) == "outdoor_wall" || std::string(scene.Name) == "large_level";
		if (rebake)
		{
			IrradianceVolumeManager* manager = RenderManager::GetInstance()->GetIrradianceVolumeManager();
			{
				// Not held while saving the frame below, that locks the context itself
				LockedContext lockedContext = RenderManager::GetInstance()->GetDeviceResources()->GetLockedDeviceContext();
				means.push_back(manager->GetMeanIrradiance(lockedContext.GetContext()));
			}
			// The frame too: reflection probes are baked again after the volume
			Microsoft::WRL::ComPtr<ID3D11Resource> frame;
			RenderManager::GetInstance()->GetDeviceResources()->GetPostSRV()->GetResource(frame.GetAddressOf());
			Microsoft::WRL::ComPtr<ID3D11Texture2D> frameTexture;
			if (SUCCEEDED(frame.As(&frameTexture)))
			{
				EditorUtils::SaveTextureToBitmap(frameTexture.Get(), IOManager::ExecutableDirectory / (std::string("gitest_") + scene.Name + "_bake" + std::to_string(means.size()) + ".bmp"));
			}
			Logger::Warning("GITEST {} bake {}: mean probe irradiance {:.5f} {:.5f} {:.5f}", scene.Name, means.size(), means.back().x, means.back().y, means.back().z);
			if (means.size() < 3)
			{
				manager->RequestBake();
				sceneFrame = 2;
				settledFrames = 0;
				return;
			}
			const float first = means.front().x + means.front().y + means.front().z;
			const float last = means.back().x + means.back().y + means.back().z;
			if (std::abs(last - first) > first * 0.01f)
			{
				Logger::Error("GITEST rebake FAILED: {} changed from {} to {} over {} bakes", scene.Name, first, last, means.size());
			}
			else
			{
				Logger::Warning("GITEST rebake ok: {} stays at {}", scene.Name, last);
			}
			means.clear();
		}
	}

	DeviceResources* deviceResources = RenderManager::GetInstance()->GetDeviceResources();
	Microsoft::WRL::ComPtr<ID3D11Resource> resource;
	deviceResources->GetPostSRV()->GetResource(resource.GetAddressOf());
	Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
	const std::filesystem::path path = IOManager::ExecutableDirectory / (std::string("gitest_") + scene.Name + ".bmp");
	if (SUCCEEDED(resource.As(&texture)) && EditorUtils::SaveTextureToBitmap(texture.Get(), path))
	{
		Logger::Info("GITEST saved {} (expect {}), {} probes, {} in geometry", path.string(), scene.ExpectDark ? "dark" : "lit",
			volumes->GetProbeCount(), volumes->GetInsideCount());
	}

	// Baked data round trip: saved, loaded back and saved again must give the same file
	{
		IrradianceVolumeManager* manager = RenderManager::GetInstance()->GetIrradianceVolumeManager();
		LockedContext lockedContext = deviceResources->GetLockedDeviceContext();
		const std::filesystem::path first = IOManager::ExecutableDirectory / "gitest_bake.gi";
		const std::filesystem::path second = IOManager::ExecutableDirectory / "gitest_bake2.gi";
		const auto readFile = [](const std::filesystem::path& file)
		{
			std::ifstream stream(file, std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
		};
		const bool ok = manager->SaveBakedData(lockedContext.GetContext(), first) && manager->LoadBakedData(lockedContext.GetContext(), first) &&
			manager->SaveBakedData(lockedContext.GetContext(), second) && readFile(first) == readFile(second);
		if (ok)
		{
			Logger::Info("GITEST baked data round trip ok ({} bytes)", std::filesystem::file_size(first));
		}
		else
		{
			Logger::Error("GITEST baked data round trip FAILED");
		}
	}

	clear();
	sceneIndex++;
	sceneFrame = 0;
	if (!onlyScene.empty())
	{
		sceneIndex = scenes.size();
	}
}
