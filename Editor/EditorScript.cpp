#include "EditorScript.h"
#include "Effect.h"
#include <chrono>
#include "Editor.h"
#include "EditorUtils.h"
#include "EditorCameraController.h"
#include "LevelBuilder.h"
#include "IOManager.h"
#include "InputManager.h"
#include "iRender.h"
#include "RenderManager.h"
#include "ObjectManager.h"
#include "ResourceManager.h"
#include "GameObject.h"
#include "DeviceResources.h"
#include "Logger.h"
#include "PhysicsVisualizer.h"
#include "DefaultMaterial.h"
#include "TerrainComponent.h"
#include "TerrainEditor.h"
#include "TerrainRenderer.h"
#include "GpuProfiler.h"
#include "src/IMGUI/imgui.h"
#include "src/IMGUI/imgui_internal.h"
#include <fstream>
#include <sstream>
#include <algorithm>

namespace
{
	struct KeyInfo
	{
		ImGuiKey Key = ImGuiKey_None;
		int VirtualKey = 0;
	};

	KeyInfo FindKey(std::string name)
	{
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (name.size() == 1 && name[0] >= 'a' && name[0] <= 'z')
		{
			return { static_cast<ImGuiKey>(ImGuiKey_A + (name[0] - 'a')), 'A' + (name[0] - 'a') };
		}
		if (name.size() == 1 && name[0] >= '0' && name[0] <= '9')
		{
			return { static_cast<ImGuiKey>(ImGuiKey_0 + (name[0] - '0')), '0' + (name[0] - '0') };
		}
		if (name.size() >= 2 && name[0] == 'f' && std::isdigit(static_cast<unsigned char>(name[1])))
		{
			const int number = std::atoi(name.c_str() + 1);
			if (number >= 1 && number <= 12)
			{
				return { static_cast<ImGuiKey>(ImGuiKey_F1 + number - 1), VK_F1 + number - 1 };
			}
		}
		static const std::pair<const char*, KeyInfo> named[] =
		{
			{ "enter", { ImGuiKey_Enter, VK_RETURN } },
			{ "escape", { ImGuiKey_Escape, VK_ESCAPE } },
			{ "backspace", { ImGuiKey_Backspace, VK_BACK } },
			{ "delete", { ImGuiKey_Delete, VK_DELETE } },
			{ "tab", { ImGuiKey_Tab, VK_TAB } },
			{ "space", { ImGuiKey_Space, VK_SPACE } },
			{ "pageup", { ImGuiKey_PageUp, VK_PRIOR } },
			{ "pagedown", { ImGuiKey_PageDown, VK_NEXT } },
			{ "up", { ImGuiKey_UpArrow, VK_UP } },
			{ "down", { ImGuiKey_DownArrow, VK_DOWN } },
			{ "left", { ImGuiKey_LeftArrow, VK_LEFT } },
			{ "right", { ImGuiKey_RightArrow, VK_RIGHT } },
			{ "[", { ImGuiKey_LeftBracket, VK_OEM_4 } },
			{ "]", { ImGuiKey_RightBracket, VK_OEM_6 } },
			{ "-", { ImGuiKey_Minus, VK_OEM_MINUS } },
			{ "=", { ImGuiKey_Equal, VK_OEM_PLUS } },
			{ ".", { ImGuiKey_Period, VK_OEM_PERIOD } },
			{ ",", { ImGuiKey_Comma, VK_OEM_COMMA } },
			// Modifiers: ImGui only gets the modifier flag, the backend releases a left shift key it doesn't see held
			{ "ctrl", { ImGuiMod_Ctrl, VK_CONTROL } },
			{ "shift", { ImGuiMod_Shift, VK_SHIFT } },
			{ "alt", { ImGuiMod_Alt, VK_MENU } },
		};
		for (const auto& [keyName, info] : named)
		{
			if (name == keyName)
			{
				return info;
			}
		}
		return {};
	}

	// Script positions are pixels of the main window, ImGui's are desktop coordinates (editor windows can be OS windows)
	bool ToScreen(const Math::Vector3& position, float& x, float& y)
	{
		Math::Vector2 screen;
		if (!EditorUtils::WorldToScreen(position, screen))
		{
			return false;
		}
		const ImVec2 origin = ImGui::GetMainViewport()->Pos;
		x = screen.x - origin.x;
		y = screen.y - origin.y;
		return true;
	}

	// The mouse at a main window pixel, over whichever OS window of the editor is there
	void SendMousePosition(float x, float y)
	{
		ImGuiIO& io = ImGui::GetIO();
		const ImVec2 origin = ImGui::GetMainViewport()->Pos;
		const ImVec2 position(origin.x + x, origin.y + y);
		io.AddMousePosEvent(position.x, position.y);
		// Secondary OS windows are in front of the main window where they overlap it
		ImGuiID hovered = ImGui::GetMainViewport()->ID;
		const ImGuiPlatformIO& platformIO = ImGui::GetPlatformIO();
		for (int i = 1; i < platformIO.Viewports.Size; i++)
		{
			const ImGuiViewport* viewport = platformIO.Viewports[i];
			if (position.x >= viewport->Pos.x && position.y >= viewport->Pos.y &&
				position.x < viewport->Pos.x + viewport->Size.x && position.y < viewport->Pos.y + viewport->Size.y)
			{
				hovered = viewport->ID;
			}
		}
		io.AddMouseViewportEvent(hovered);
	}
}

void EditorScript::Load()
{
	m_loaded = true;
	const auto& arguments = IOManager::LaunchArguments;
	const auto found = std::find(arguments.begin(), arguments.end(), "-editorscript");
	if (found == arguments.end() || found + 1 == arguments.end())
	{
		return;
	}
	std::ifstream file(*(found + 1));
	if (!file)
	{
		Logger::Error("Could not open editor script {}", *(found + 1));
		return;
	}
	std::string line;
	while (std::getline(file, line))
	{
		line.erase(0, line.find_first_not_of(" \t\r"));
		line.erase(line.find_last_not_of(" \t\r") + 1);
		if (!line.empty() && line[0] != '#')
		{
			m_lines.push_back(line);
		}
	}
	const auto out = std::find(arguments.begin(), arguments.end(), "-scriptout");
	m_outDirectory = out != arguments.end() && out + 1 != arguments.end() ? std::filesystem::path(*(out + 1)) : IOManager::ExecutableDirectory / "script_out";
	std::error_code error;
	std::filesystem::create_directories(m_outDirectory, error);
	m_enabled = true;

	// The script's window layout must not end up in the user's imgui.ini, and saved docking would pin the windows
	ImGui::GetIO().IniFilename = nullptr;
	Logger::Warning("SCRIPT loaded {} commands from {}", m_lines.size(), *(found + 1));
}

void EditorScript::Step()
{
	if (!m_loaded)
	{
		Load();
	}
	if (!m_enabled)
	{
		return;
	}
	m_frame++;
	ImGuiIO& io = ImGui::GetIO();

	for (auto it = m_pendingReleases.begin(); it != m_pendingReleases.end();)
	{
		if (--it->second <= 0)
		{
			SetKey(it->first, false);
			it = m_pendingReleases.erase(it);
		}
		else
		{
			++it;
		}
	}

	if (m_moveFrames > 0)
	{
		m_moveFrame++;
		const float t = std::min(1.0f, static_cast<float>(m_moveFrame) / static_cast<float>(m_moveFrames));
		if (m_moveAim)
		{
			ToScreen(m_aimFrom + (m_aimTo - m_aimFrom) * t, m_mouseX, m_mouseY);
		}
		else
		{
			m_mouseX = m_moveFromX + (m_moveToX - m_moveFromX) * t;
			m_mouseY = m_moveFromY + (m_moveToY - m_moveFromY) * t;
		}
		if (m_moveFrame >= m_moveFrames)
		{
			m_moveFrames = 0;
		}
	}
	// Every frame: the backend adds the real cursor position before this when the window has focus
	SendMousePosition(m_mouseX, m_mouseY);
	// The editor camera turns with raw mouse movement (WM_INPUT), scripted moves send it too
	InputManager::GetInstance()->RegisterMousePosition(Math::Vector2(m_mouseX - m_rawMouseX, m_mouseY - m_rawMouseY));
	m_rawMouseX = m_mouseX;
	m_rawMouseY = m_mouseY;

	// Startup (project loading, first frames) settles before the script starts
	if (m_frame < 30 || m_moveFrames > 0)
	{
		return;
	}
	if (m_wait > 0)
	{
		m_wait--;
		return;
	}
	if (m_waitUntil > std::chrono::steady_clock::now())
	{
		return;
	}
	if (m_profileFrames > 0)
	{
		ProfileFrame();
		return;
	}
	if (m_waitForBake)
	{
		if (RenderManager::GetInstance()->GetIrradianceVolumeManager()->IsBaking())
		{
			return;
		}
		m_waitForBake = false;
	}
	if (m_line < m_lines.size())
	{
		const std::string line = m_lines[m_line++];
		Logger::Warning("SCRIPT {}: {}", m_line, line);
		RunCommand(line);
	}
}

void EditorScript::LateStep()
{
	if (m_enabled && m_layout)
	{
		ApplyLayout();
	}
}

void EditorScript::SetMouse(float x, float y)
{
	m_mouseX = x;
	m_mouseY = y;
	SendMousePosition(x, y);
}

void EditorScript::SetButton(int button, bool down)
{
	m_buttons[button] = down;
	ImGui::GetIO().AddMouseButtonEvent(button, down);
	InputManager::GetInstance()->RegisterInput(button == 0 ? InputId::Mouse1 : InputId::Mouse2, down ? InputManager::KeyState::Pressed : InputManager::KeyState::Released);
}

void EditorScript::SetKey(const std::string& name, bool down)
{
	const KeyInfo key = FindKey(name);
	if (key.Key == ImGuiKey_None)
	{
		Logger::Error("SCRIPT unknown key {}", name);
		return;
	}
	ImGui::GetIO().AddKeyEvent(key.Key, down);
	InputManager::GetInstance()->RegisterInput(static_cast<InputId>(key.VirtualKey), down ? InputManager::KeyState::Pressed : InputManager::KeyState::Released);
}

void EditorScript::ApplyLayout()
{
	// The level builder docked on the left like in the default layout, the viewport fills the rest
	// In the main window, ImGui positions are desktop coordinates
	const ImVec2 origin = ImGui::GetMainViewport()->Pos;
	const ImVec2 display = ImGui::GetMainViewport()->Size;
	const float top = 22.0f;
	const float panel = 380.0f;
	const std::pair<const char*, ImRect> windows[] =
	{
		{ "Level Builder", ImRect(origin.x, origin.y + top, origin.x + panel, origin.y + display.y) },
		{ "Viewport", ImRect(origin.x + panel, origin.y + top, origin.x + display.x, origin.y + display.y) },
	};
	// Everything else floats somewhere without the saved layout, it goes out of the way
	for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows)
	{
		const bool ours = window->Name == std::string("Level Builder") || window->Name == std::string("Viewport");
		const bool special = (window->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoTitleBar)) != 0;
		// The prefab editor has no ImGui title bar, it stays where it is (its own OS window)
		if (!ours && !special && !window->DockNode && window->Active)
		{
			ImGui::SetWindowPos(window, ImVec2(origin.x + display.x + 100.0f, origin.y));
		}
	}
	for (const auto& [name, rect] : windows)
	{
		ImGuiWindow* window = ImGui::FindWindowByName(name);
		if (!window)
		{
			continue;
		}
		if (window->DockNode)
		{
			ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), window);
			continue;
		}
		ImGui::SetWindowPos(name, rect.Min);
		ImGui::SetWindowSize(name, rect.GetSize());
	}
	// Focused once: focusing every frame took clicks away from the panel's buttons and fields
	if (!m_focused && ImGui::FindWindowByName("Viewport"))
	{
		ImGui::SetWindowFocus("Viewport");
		m_focused = true;
	}
}

void EditorScript::RunCommand(const std::string& line)
{
	std::istringstream stream(line);
	std::string command;
	stream >> command;
	Editor* editor = Editor::GetInstance();

	if (command == "wait")
	{
		stream >> m_wait;
	}
	else if (command == "waitseconds")
	{
		// Wall clock, so timed effects are caught at the same moment however fast the build runs
		float seconds = 0.0f;
		stream >> seconds;
		m_waitUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long long>(seconds * 1000.0f));
	}
	else if (command == "window")
	{
		// Size of the editor's client area in pixels
		int width = 1600, height = 900;
		stream >> width >> height;
		RECT rect{ 0, 0, width, height };
		HWND window = Render::GetWindowHandle();
		AdjustWindowRect(&rect, static_cast<DWORD>(GetWindowLongPtr(window, GWL_STYLE)), GetMenu(window) != nullptr);
		SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	}
	else if (command == "layout")
	{
		m_layout = true;
	}
	else if (command == "ini")
	{
		// A user's window layout to try things in, read only: scripted runs never save imgui.ini
		std::string path;
		std::getline(stream >> std::ws, path);
		if (!std::filesystem::exists(path))
		{
			Logger::Error("SCRIPT ini file not found: {}", path);
			return;
		}
		ImGui::LoadIniSettingsFromDisk(path.c_str());
	}
	else if (command == "play")
	{
		editor->StartSimulation();
	}
	else if (command == "stop")
	{
		editor->StopSimulation();
	}
	else if (command == "fullscreen")
	{
		std::string value;
		stream >> value;
		editor->SetGameFullscreen(value != "off");
	}
	else if (command == "buildgame")
	{
		std::string folder;
		std::getline(stream >> std::ws, folder);
		editor->m_gameBuilder.BuildNow(std::filesystem::path(std::u8string(folder.begin(), folder.end())));
	}
	else if (command == "select")
	{
		std::string name;
		std::getline(stream >> std::ws, name);
		GameObject* gameObject = ObjectManager::GetMainInstance()->FindGameObject(name);
		if (gameObject == nullptr)
		{
			Logger::Error("SCRIPT no object named {}", name);
		}
		editor->GetObjectSelector()->SetSelectedGameObject(gameObject);
	}
	else if (command == "terrainpaint")
	{
		// A paint dab held for a number of 60 fps steps at a world point, with the terrain editor's paint brush
		int layer = 0, steps = 30;
		float radius = 3.0f, hardness = 1.0f, strength = 1.0f;
		Math::Vector3 at;
		std::string name;
		stream >> layer >> radius >> hardness >> strength >> steps >> at.x >> at.y >> at.z;
		std::getline(stream >> std::ws, name);
		GameObject* gameObject = ObjectManager::GetMainInstance()->FindGameObject(name);
		auto terrain = gameObject ? gameObject->GetComponentOfType<TerrainComponent>() : nullptr;
		if (!terrain || !terrain->HasData())
		{
			Logger::Error("SCRIPT no terrain on an object named {}", name);
		}
		else
		{
			if (!editor->m_terrainEditor || editor->m_terrainEditor->GetTerrain() != terrain.get())
			{
				editor->OpenTerrainEditor(terrain.get());
			}
			TerrainEditor& brush = *editor->m_terrainEditor;
			brush.m_tool = TerrainEditor::Tool::Paint;
			brush.m_ruleBrush = false;
			brush.m_layer = layer;
			brush.m_paintOpacity = 1.0f;
			brush.m_brush.Radius = radius;
			brush.m_brush.Hardness = hardness;
			brush.m_brush.Strength = strength;
			const Math::Vector3 local = terrain->WorldToTerrain(at);
			brush.m_hasHit = true;
			brush.m_hitLocal = local;
			brush.BeginStroke(*terrain, local);
			for (int i = 0; i < steps; i++)
			{
				brush.ApplyStroke(*terrain, local, 1.0f / 60.0f);
			}
			brush.EndStroke(*terrain);
			const TerrainData& data = *terrain->GetData();
			const int cx = std::clamp(static_cast<int>(local.x / data.CellSize), 0, data.Resolution - 1);
			const int cz = std::clamp(static_cast<int>(local.z / data.CellSize), 0, data.Resolution - 1);
			const size_t cell = static_cast<size_t>(cz) * data.Resolution + cx;
			Logger::Warning("SCRIPT terrainpaint at local ({}, {}), ground height {} (local), {} cells of {} m, splat {:08x} {:08x}, grass {:08x}",
				local.x, local.z, data.SampleHeight(local.x, local.z), data.Resolution, data.CellSize, data.Splat[0][cell], data.Splat[1][cell], data.Grass[cell]);
		}
	}
	else if (command == "terraintoggle")
	{
		// Turns a terrain's ground details or grass on or off, to tell apart what is drawn on a layer
		std::string what, value, name;
		stream >> what >> value;
		std::getline(stream >> std::ws, name);
		GameObject* gameObject = ObjectManager::GetMainInstance()->FindGameObject(name);
		auto terrain = gameObject ? gameObject->GetComponentOfType<TerrainComponent>() : nullptr;
		if (!terrain)
		{
			Logger::Error("SCRIPT no terrain on an object named {}", name);
		}
		else if (what == "grounddetails")
		{
			terrain->GetSettings().GroundDetails = value != "off";
		}
		else
		{
			// "grass" = every type, "grass1".."grass4" = one
			const int only = what.size() > 5 ? std::atoi(what.c_str() + 5) - 1 : -1;
			auto& types = terrain->GetGrassTypes();
			for (int g = 0; g < static_cast<int>(types.size()); g++)
			{
				if (only < 0 || g == only)
				{
					types[g].Enabled = value != "off";
				}
			}
		}
	}
	else if (command == "terrainprobe")
	{
		// Logs what the cells within a radius of a world point hold: how many have each layer and each painted grass type
		Math::Vector3 at;
		float radius = 3.0f;
		std::string name;
		stream >> at.x >> at.y >> at.z >> radius;
		std::getline(stream >> std::ws, name);
		GameObject* gameObject = ObjectManager::GetMainInstance()->FindGameObject(name);
		auto terrain = gameObject ? gameObject->GetComponentOfType<TerrainComponent>() : nullptr;
		if (terrain && terrain->HasData())
		{
			const TerrainData& data = *terrain->GetData();
			const Math::Vector3 local = terrain->WorldToTerrain(at);
			int cells = 0, layer[TerrainData::MaxLayers] = {}, grass[4] = {}, grassMax[4] = {};
			for (int z = static_cast<int>((local.z - radius) / data.CellSize); z <= static_cast<int>((local.z + radius) / data.CellSize); z++)
			{
				for (int x = static_cast<int>((local.x - radius) / data.CellSize); x <= static_cast<int>((local.x + radius) / data.CellSize); x++)
				{
					if (x < 0 || z < 0 || x >= data.Resolution || z >= data.Resolution)
					{
						continue;
					}
					const size_t i = static_cast<size_t>(z) * data.Resolution + x;
					cells++;
					for (int l = 0; l < TerrainData::MaxLayers; l++)
					{
						layer[l] += ((data.Splat[l / 4][i] >> ((l % 4) * 8)) & 0xFF) > 0 ? 1 : 0;
					}
					for (int g = 0; g < 4; g++)
					{
						const int v = (data.Grass[i] >> (g * 8)) & 0xFF;
						grass[g] += v > 0 ? 1 : 0;
						grassMax[g] = std::max(grassMax[g], v);
					}
				}
			}
			Logger::Warning("SCRIPT terrainprobe {} cells: cells with layer 0-7: {} {} {} {} {} {} {} {}, painted grass 0-3: {} {} {} {} (max {} {} {} {})",
				cells, layer[0], layer[1], layer[2], layer[3], layer[4], layer[5], layer[6], layer[7], grass[0], grass[1], grass[2], grass[3],
				grassMax[0], grassMax[1], grassMax[2], grassMax[3]);
			for (const TerrainGrassType& g : terrain->GetGrassTypes())
			{
				Logger::Warning("SCRIPT terrainprobe grass '{}': enabled {}, grows on layer {} at {}", g.Name, g.Enabled, g.Layer, g.LayerDensity);
			}
		}
	}
	else if (command == "terrainview")
	{
		std::string name;
		stream >> name;
		TerrainRenderer::GetDebugView() = name == "layers" ? TerrainRenderer::DebugView::Layers : name == "slope" ? TerrainRenderer::DebugView::Slope :
			name == "lod" ? TerrainRenderer::DebugView::Lod : TerrainRenderer::DebugView::None;
	}
	else if (command == "levelbuilder")
	{
		editor->SetLevelBuilderActive(true);
	}
	else if (command == "camera")
	{
		Math::Vector3 position, target;
		stream >> position.x >> position.y >> position.z >> target.x >> target.y >> target.z;
		editor->GetEditorCameraController()->LookAt(position, target);
	}
	else if (command == "prefabcamera")
	{
		// The selected tab of the prefab / effect editor window
		Math::Vector3 position, target;
		stream >> position.x >> position.y >> position.z >> target.x >> target.y >> target.z;
		if (!editor->GetPrefabEditor()->LookAt(position, target))
		{
			Logger::Error("SCRIPT prefabcamera: no prefab or effect tab is open");
		}
	}
	else if (command == "origin")
	{
		// Later move and moveto positions are pixels of the prefab editor's OS window, or of the main window again
		std::string which;
		stream >> which;
		m_origin = ImVec2(0.0f, 0.0f);
		if (which == "prefab")
		{
			const ImGuiWindow* prefabWindow = ImGui::FindWindowByName("###PrefabEditor");
			if (prefabWindow && prefabWindow->Viewport)
			{
				const ImVec2 main = ImGui::GetMainViewport()->Pos;
				m_origin = ImVec2(prefabWindow->Viewport->Pos.x - main.x, prefabWindow->Viewport->Pos.y - main.y);
			}
			else
			{
				Logger::Error("SCRIPT the prefab editor is not open");
			}
		}
	}
	else if (command == "move")
	{
		float x = 0.0f, y = 0.0f;
		stream >> x >> y;
		SetMouse(m_origin.x + x, m_origin.y + y);
	}
	else if (command == "aim")
	{
		Math::Vector3 position;
		stream >> position.x >> position.y >> position.z;
		float x = 0.0f, y = 0.0f;
		if (ToScreen(position, x, y))
		{
			SetMouse(x, y);
		}
		else
		{
			Logger::Error("SCRIPT {} {} {} is behind the camera", position.x, position.y, position.z);
		}
	}
	else if (command == "moveto")
	{
		m_moveFromX = m_mouseX;
		m_moveFromY = m_mouseY;
		stream >> m_moveToX >> m_moveToY >> m_moveFrames;
		m_moveToX += m_origin.x;
		m_moveToY += m_origin.y;
		m_moveFrames = std::max(m_moveFrames, 1);
		m_moveFrame = 0;
		m_moveAim = false;
	}
	else if (command == "aimto")
	{
		Math::Vector3 target;
		stream >> target.x >> target.y >> target.z >> m_moveFrames;
		m_moveFrames = std::max(m_moveFrames, 1);
		m_moveFrame = 0;
		m_moveAim = true;
		m_aimTo = target;
		// Starts from the world point under the current mouse position on the same depth as the target
		m_aimFrom = target;
		Math::Vector3 origin, direction;
		if (EditorUtils::CursorToWorldDirection(origin, direction))
		{
			m_aimFrom = origin + direction * (target - origin).Length();
		}
	}
	else if (command == "down" || command == "up")
	{
		SetButton(0, command == "down");
	}
	else if (command == "wheel")
	{
		float delta = 0.0f;
		stream >> delta;
		ImGui::GetIO().AddMouseWheelEvent(0.0f, delta);
		// The game's input too (Input:GetMouseWheel, a carried object's distance), like WM_MOUSEWHEEL
		InputManager::GetInstance()->RegisterMouseWheel(delta);
	}
	else if (command == "rdown" || command == "rup")
	{
		SetButton(1, command == "rdown");
	}
	else if (command == "click" || command == "dblclick")
	{
		// Pressed now, released after the engine input has seen the press
		SetButton(0, true);
		const std::vector<std::string> release = command == "click" ? std::vector<std::string>{ "wait 2", "up" } : std::vector<std::string>{ "wait 2", "up", "wait 1", "down", "wait 2", "up" };
		m_lines.insert(m_lines.begin() + m_line, release.begin(), release.end());
		// The inserted lines are not echoed as script lines, the numbering refers to them too
	}
	else if (command == "key")
	{
		std::string name;
		stream >> name;
		SetKey(name, true);
		m_pendingReleases.emplace_back(name, 3);
	}
	else if (command == "hold" || command == "release")
	{
		std::string name;
		stream >> name;
		SetKey(name, command == "hold");
	}
	else if (command == "type")
	{
		std::string text;
		std::getline(stream, text);
		text.erase(0, text.find_first_not_of(' '));
		ImGui::GetIO().AddInputCharactersUTF8(text.c_str());
	}
	else if (command == "shot")
	{
		std::string name;
		stream >> name;
		editor->RequestScreenshot(m_outDirectory / (name + ".bmp"));
	}
	else if (command == "dump")
	{
		editor->GetLevelBuilder()->LogState();
	}
	else if (command == "physics")
	{
		// View > Physics Shapes: on / off, optional distance
		std::string state;
		float distance = 0.0f;
		stream >> state >> distance;
		PhysicsVisualizer::GetSettings().Enabled = state == "on";
		if (distance > 0.0f)
		{
			PhysicsVisualizer::GetSettings().MaxDistance = distance;
		}
	}
	else if (command == "viewmode")
	{
		std::string name;
		stream >> name;
		PbrRender::RenderMode& mode = RenderManager::GetInstance()->GetPbrRenderer()->m_renderMode;
		mode = name == "unlit" ? PbrRender::RENDER_MODE_UNLIT : name == "lighting" ? PbrRender::RENDER_MODE_LIGHTING :
			name == "indirect" ? PbrRender::RENDER_MODE_INDIRECT : PbrRender::RENDER_MODE_DEFAULT;
	}
	else if (command == "bakegi")
	{
		// The project's baked file is neither used nor overwritten, scripted runs don't change the project
		IrradianceVolumeManager* volumes = RenderManager::GetInstance()->GetIrradianceVolumeManager();
		volumes->SetUseBakedFiles(false);
		volumes->RequestBake();
		// The grid is rebuilt after the volume has been still for a few frames, the bake starts then
		m_wait = 30;
		m_waitForBake = true;
	}
	else if (command == "openeffect")
	{
		std::string name;
		stream >> name;
		auto effect = ResourceManager::GetInstance()->GetResource<EffectAsset>(name, true);
		if (effect)
		{
			editor->GetPrefabEditor()->Open(effect);
		}
		else
		{
			Logger::Error("SCRIPT effect not found: {}", name);
		}
	}
	else if (command == "openprefab")
	{
		std::string name;
		std::getline(stream >> std::ws, name);
		if (auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>(name))
		{
			editor->GetPrefabEditor()->Open(prefab);
		}
		else
		{
			Logger::Error("SCRIPT no prefab named {}", name);
		}
	}
	else if (command == "placeprobes")
	{
		editor->PlaceReflectionProbes();
	}
	else if (command == "savegi")
	{
		std::string name;
		stream >> name;
		LockedContext lockedContext = RenderManager::GetInstance()->GetDeviceResources()->GetLockedDeviceContext();
		RenderManager::GetInstance()->GetIrradianceVolumeManager()->SaveBakedData(lockedContext.GetContext(), m_outDirectory / name);
	}
	else if (command == "importfolder")
	{
		// Asset browser folder that "import" puts the created .model/.anim/.material files in
		std::string folder;
		std::getline(stream >> std::ws, folder);
		std::filesystem::create_directories(folder);
		editor->GetAssetBrowser()->m_currentOpenFolder = folder;
	}
	else if (command == "import")
	{
		// The same as dropping the file on the editor window
		std::string file;
		std::getline(stream >> std::ws, file);
		editor->HandleDropFile({ std::filesystem::path(file) }, false);
		Logger::Warning("SCRIPT imported {}", file);
	}
	else if (command == "importsplit")
	{
		// The import window's "Separate models" choice for later model imports
		std::string value;
		stream >> value;
		editor->SetModelImportSplit(value == "on" || value == "1");
	}
	else if (command == "importmaterial")
	{
		// The import window's material for all meshes, "none" imports the file's materials again
		std::string name;
		std::getline(stream >> std::ws, name);
		std::shared_ptr<DefaultMaterial> material;
		if (!name.empty() && name != "none")
		{
			material = ResourceManager::GetInstance()->GetResource<DefaultMaterial>(name);
			if (!material)
			{
				Logger::Warning("SCRIPT importmaterial: no material {}", name);
			}
		}
		editor->SetModelImportMaterial(material);
	}
	else if (command == "log")
	{
		std::string text;
		std::getline(stream, text);
		Logger::Warning("SCRIPT LOG{}", text);
	}
	else if (command == "profile")
	{
		m_profileFrames = 300;
		m_profileName = "profile";
		stream >> m_profileFrames >> m_profileName;
		m_profile = ProfileStats();
		m_profile.Last = std::chrono::steady_clock::now();
		GpuProfiler::Get().Enabled = true;
		GpuProfiler::VSync = false;
	}
	else if (command == "quit")
	{
		Logger::Warning("SCRIPT done");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
	else
	{
		Logger::Error("SCRIPT unknown command: {}", line);
	}
}

void EditorScript::ProfileFrame()
{
	const auto now = std::chrono::steady_clock::now();
	const float frameMs = std::chrono::duration<float, std::milli>(now - m_profile.Last).count();
	m_profile.Last = now;
	ProfileStats& s = m_profile;
	const GpuProfiler& profiler = GpuProfiler::Get();
	// The first frames after turning the profiler on have no results yet, and the vsync change settles
	if (s.Skip > 0 || profiler.GetGpuResults().empty())
	{
		s.Skip--;
		return;
	}
	m_profileFrames--;
	s.FrameTimes.push_back(frameMs);
	for (const auto& r : profiler.GetGpuResults())
	{
		if (s.Gpu.find(r.Name) == s.Gpu.end())
		{
			s.GpuOrder.push_back(r.Name);
		}
		s.Gpu[r.Name] += r.Milliseconds;
		s.GpuTriangles[r.Name] += static_cast<double>(r.Triangles);
		s.GpuDraws[r.Name] += r.Draws;
	}
	for (const auto& r : profiler.GetCpuResults())
	{
		if (s.Cpu.find(r.Name) == s.Cpu.end())
		{
			s.CpuOrder.push_back(r.Name);
		}
		s.Cpu[r.Name] += r.Milliseconds;
	}
	s.GpuFrame += profiler.GetGpuFrameTime();
	s.Draws += profiler.GetDrawStats().Draws;
	s.Triangles += static_cast<double>(profiler.GetDrawStats().Triangles);
	s.Samples++;
	if (m_profileFrames > 0)
	{
		return;
	}

	std::vector<float> sorted = s.FrameTimes;
	std::sort(sorted.begin(), sorted.end());
	double sum = 0.0;
	for (float ms : sorted)
	{
		sum += ms;
	}
	const double average = sum / std::max<size_t>(1, sorted.size());
	std::ostringstream report;
	report.setf(std::ios::fixed);
	report.precision(2);
	const ImVec2 size = ImGui::GetMainViewport()->Size;
	report << m_profileName << ", " << static_cast<int>(size.x) << " x " << static_cast<int>(size.y) << " window, "
#ifdef _DEBUG
		<< "Debug";
#else
		<< "Release";
#endif
	report << ", " << s.Samples << " frames\n";
	report << average << " ms average (" << 1000.0 / average << " fps), 95%: " << sorted[static_cast<size_t>(sorted.size() * 0.95)] << " ms\n";
	report << "draws " << s.Draws / s.Samples << ", triangles " << s.Triangles / s.Samples / 1e6 << " M\n";
	report << "GPU " << s.GpuFrame / s.Samples << " ms:\n";
	for (const std::string& name : s.GpuOrder)
	{
		report << "   " << s.Gpu[name] / s.Samples << "  " << name;
		if (s.GpuDraws[name] > 0.0)
		{
			report << "   (" << s.GpuDraws[name] / s.Samples << " draws, " << s.GpuTriangles[name] / s.Samples / 1e6 << " M triangles)";
		}
		report << "\n";
	}
	report << "CPU:\n";
	for (const std::string& name : s.CpuOrder)
	{
		report << "   " << s.Cpu[name] / s.Samples << "  " << name << "\n";
	}
	std::filesystem::create_directories(m_outDirectory);
	std::ofstream(m_outDirectory / (m_profileName + ".txt")) << report.str();
	Logger::Warning("SCRIPT profile {}: {:.2f} ms ({:.0f} fps), GPU {:.2f} ms", m_profileName, average, 1000.0 / average, s.GpuFrame / s.Samples);
	GpuProfiler::Get().Enabled = false;
	m_profileFrames = 0;
}
