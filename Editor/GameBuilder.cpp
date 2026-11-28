#include "GameBuilder.h"

#include <Windows.h>
#include <shobjidl.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>

#include "Editor.h"
#include "IOManager.h"
#include "Json.h"
#include "Logger.h"
#include "iRender.h"
#include "src/IMGUI/imgui.h"

namespace fs = std::filesystem;

namespace
{
	std::string ToLower(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	std::string ToUtf8(const fs::path& path)
	{
		const std::u8string text = path.u8string();
		return std::string(text.begin(), text.end());
	}

	fs::path FromUtf8(const std::string& text)
	{
		return fs::path(std::u8string(text.begin(), text.end()));
	}

	fs::path RunningExe()
	{
		wchar_t path[MAX_PATH * 4];
		const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
		return fs::path(std::wstring(path, length));
	}

	// This editor's configuration (the CRT is linked statically, there is no debug DLL to look for)
	bool IsDebugBuild()
	{
#ifdef _DEBUG
		return true;
#else
		return false;
#endif
	}

	// x64/Release/Spectral.exe beside a running x64/Debug build
	fs::path ReleaseExeBeside(const fs::path& exe)
	{
		const fs::path candidate = exe.parent_path().parent_path() / "Release" / "Spectral.exe";
		std::error_code error;
		return fs::exists(candidate, error) ? candidate : fs::path();
	}

	bool IsInside(const fs::path& child, const fs::path& parent)
	{
		std::error_code error;
		const fs::path a = fs::weakly_canonical(child, error);
		const fs::path b = fs::weakly_canonical(parent, error);
		auto lower = [](std::wstring s) { std::transform(s.begin(), s.end(), s.begin(), ::towlower); return s; };
		const std::wstring cs = lower(a.wstring());
		std::wstring ps = lower(b.wstring());
		while (!ps.empty() && (ps.back() == L'\\' || ps.back() == L'/'))
		{
			ps.pop_back();
		}
		return cs == ps || (cs.size() > ps.size() && cs.compare(0, ps.size(), ps) == 0 && (cs[ps.size()] == L'\\' || cs[ps.size()] == L'/'));
	}

	// Names of the DLLs a PE file imports, normal and delay loaded
	std::vector<std::string> ReadImports(const fs::path& file)
	{
		std::vector<std::string> names;
		std::ifstream in(file, std::ios::binary);
		const std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		auto read = [&](size_t offset, void* out, size_t size)
		{
			if (offset + size > data.size())
			{
				return false;
			}
			std::memcpy(out, data.data() + offset, size);
			return true;
		};
		IMAGE_DOS_HEADER dos{};
		if (!read(0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE)
		{
			return names;
		}
		DWORD signature = 0;
		IMAGE_FILE_HEADER fileHeader{};
		const size_t ntOffset = static_cast<size_t>(dos.e_lfanew);
		if (!read(ntOffset, &signature, sizeof(signature)) || signature != IMAGE_NT_SIGNATURE || !read(ntOffset + 4, &fileHeader, sizeof(fileHeader)))
		{
			return names;
		}
		const size_t optionalOffset = ntOffset + 4 + sizeof(IMAGE_FILE_HEADER);
		WORD magic = 0;
		read(optionalOffset, &magic, sizeof(magic));
		IMAGE_DATA_DIRECTORY imports{}, delayImports{};
		if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
		{
			IMAGE_OPTIONAL_HEADER64 optional{};
			read(optionalOffset, &optional, sizeof(optional));
			imports = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
			delayImports = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
		}
		else
		{
			IMAGE_OPTIONAL_HEADER32 optional{};
			read(optionalOffset, &optional, sizeof(optional));
			imports = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
			delayImports = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
		}
		std::vector<IMAGE_SECTION_HEADER> sections(fileHeader.NumberOfSections);
		const size_t sectionOffset = optionalOffset + fileHeader.SizeOfOptionalHeader;
		for (size_t i = 0; i < sections.size(); i++)
		{
			read(sectionOffset + i * sizeof(IMAGE_SECTION_HEADER), &sections[i], sizeof(IMAGE_SECTION_HEADER));
		}
		auto toOffset = [&](DWORD rva) -> size_t
		{
			for (const IMAGE_SECTION_HEADER& section : sections)
			{
				const DWORD size = std::max(section.Misc.VirtualSize, section.SizeOfRawData);
				if (rva >= section.VirtualAddress && rva < section.VirtualAddress + size)
				{
					return rva - section.VirtualAddress + section.PointerToRawData;
				}
			}
			return SIZE_MAX;
		};
		auto readName = [&](DWORD rva)
		{
			const size_t offset = toOffset(rva);
			std::string name;
			for (size_t i = offset; offset != SIZE_MAX && i < data.size() && data[i] != 0 && name.size() < 260; i++)
			{
				name += data[i];
			}
			return name;
		};
		if (imports.VirtualAddress != 0)
		{
			const size_t offset = toOffset(imports.VirtualAddress);
			for (size_t i = 0; offset != SIZE_MAX; i++)
			{
				IMAGE_IMPORT_DESCRIPTOR descriptor{};
				if (!read(offset + i * sizeof(descriptor), &descriptor, sizeof(descriptor)) || descriptor.Name == 0)
				{
					break;
				}
				names.push_back(readName(descriptor.Name));
			}
		}
		if (delayImports.VirtualAddress != 0)
		{
			const size_t offset = toOffset(delayImports.VirtualAddress);
			for (size_t i = 0; offset != SIZE_MAX; i++)
			{
				IMAGE_DELAYLOAD_DESCRIPTOR descriptor{};
				if (!read(offset + i * sizeof(descriptor), &descriptor, sizeof(descriptor)) || descriptor.DllNameRVA == 0)
				{
					break;
				}
				names.push_back(readName(descriptor.DllNameRVA));
			}
		}
		return names;
	}

	// Where a DLL the game imports comes from: the engine's folder, the one this editor loaded, then the search path.
	// Empty for Windows' own DLLs (except the VC runtime, which a player's PC may not have)
	fs::path ResolveDll(const std::string& name, const fs::path& engineFolder)
	{
		const std::string lower = ToLower(name);
		if (lower.rfind("api-ms-", 0) == 0 || lower.rfind("ext-ms-", 0) == 0)
		{
			return fs::path();
		}
		std::error_code error;
		fs::path found;
		if (fs::exists(engineFolder / name, error))
		{
			found = engineFolder / name;
		}
		const std::wstring wideName = FromUtf8(name).wstring();
		if (found.empty())
		{
			if (HMODULE module = GetModuleHandleW(wideName.c_str()))
			{
				wchar_t path[MAX_PATH * 4];
				const DWORD length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
				found = fs::path(std::wstring(path, length));
			}
		}
		if (found.empty())
		{
			wchar_t path[MAX_PATH * 4];
			const DWORD length = SearchPathW(nullptr, wideName.c_str(), nullptr, static_cast<DWORD>(std::size(path)), path, nullptr);
			if (length > 0 && length < std::size(path))
			{
				found = fs::path(std::wstring(path, length));
			}
		}
		if (found.empty())
		{
			return fs::path();
		}
		wchar_t windows[MAX_PATH];
		GetWindowsDirectoryW(windows, MAX_PATH);
		const bool runtime = lower.rfind("vcruntime", 0) == 0 || lower.rfind("msvcp", 0) == 0 || lower.rfind("concrt", 0) == 0 ||
			lower.rfind("vccorlib", 0) == 0 || lower == "ucrtbased.dll";
		if (IsInside(found, windows) && !runtime)
		{
			return fs::path();
		}
		return found;
	}

	// Copies when the target is missing or differs in size or time (copy_file keeps the time), so building again is quick
	bool CopyIfChanged(const fs::path& source, const fs::path& target)
	{
		std::error_code error;
		if (fs::exists(target, error) && fs::file_size(target, error) == fs::file_size(source, error) &&
			fs::last_write_time(target, error) == fs::last_write_time(source, error))
		{
			return false;
		}
		fs::create_directories(target.parent_path());
		fs::copy_file(source, target, fs::copy_options::overwrite_existing);
		return true;
	}

	fs::path PickFolder(const fs::path& start)
	{
		const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
		fs::path selected;
		IFileOpenDialog* dialog = nullptr;
		if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
		{
			DWORD options = 0;
			dialog->GetOptions(&options);
			dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
			dialog->SetTitle(L"Build the game into");
			std::error_code error;
			fs::path existing = start;
			while (!existing.empty() && !fs::is_directory(existing, error) && existing.has_parent_path() && existing.parent_path() != existing)
			{
				existing = existing.parent_path();
			}
			IShellItem* folder = nullptr;
			if (!existing.empty() && SUCCEEDED(SHCreateItemFromParsingName(existing.c_str(), nullptr, IID_PPV_ARGS(&folder))))
			{
				dialog->SetFolder(folder);
				folder->Release();
			}
			if (SUCCEEDED(dialog->Show(Render::GetWindowHandle())))
			{
				IShellItem* item = nullptr;
				if (SUCCEEDED(dialog->GetResult(&item)))
				{
					PWSTR path = nullptr;
					if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
					{
						selected = path;
						CoTaskMemFree(path);
					}
					item->Release();
				}
			}
			dialog->Release();
		}
		if (SUCCEEDED(init))
		{
			CoUninitialize();
		}
		return selected;
	}

	std::vector<std::string> ListScenes()
	{
		std::vector<std::string> scenes;
		std::error_code error;
		const fs::path folder = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder;
		for (const auto& entry : fs::directory_iterator(folder, error))
		{
			if (entry.is_regular_file() && ToLower(entry.path().extension().string()) == ".json")
			{
				scenes.push_back(ToUtf8(entry.path().filename()));
			}
		}
		std::sort(scenes.begin(), scenes.end());
		return scenes;
	}

	// Top level project entries that only the editor uses
	bool IsEditorOnly(const std::string& topLevelName)
	{
		const std::string lower = ToLower(topLevelName);
		return lower == ".vscode" || lower == ".vs" || lower == ".git" || lower == "shadertoolsconfig.json";
	}

	const char* WindowModes[] = { "Fullscreen", "Maximized", "Windowed" };
}

GameBuilder::~GameBuilder()
{
	if (m_thread.joinable())
	{
		m_thread.join();
	}
}

bool GameBuilder::ReadLaunchSettings(const fs::path& exeFolder, LaunchSettings& settings)
{
	std::error_code error;
	const fs::path file = exeFolder / LaunchFile;
	if (!fs::exists(file, error))
	{
		return false;
	}
	Json json = Json::ParseFile(file);
	if (json.HasError() || !json.IsObject())
	{
		return false;
	}
	settings.ProjectFolder = exeFolder / FromUtf8(json.Has("Project") ? json["Project"].AsString() : std::string(DataFolder));
	settings.Title = json.Has("Title") ? json["Title"].AsString() : std::string("Game");
	settings.Window = json.Has("Window") ? json["Window"].AsString() : std::string("Fullscreen");
	if (json.Has("Width") && json["Width"].IsInt())
	{
		settings.Width = json["Width"].AsInt();
	}
	if (json.Has("Height") && json["Height"].IsInt())
	{
		settings.Height = json["Height"].AsInt();
	}
	return true;
}

void GameBuilder::Open()
{
	m_openRequested = true;
	if (m_running)
	{
		return;
	}
	// Defaults from the open project, kept between openings once set
	if (m_settings.Name.empty())
	{
		std::string name = IOManager::ProjectName.empty() ? ToUtf8(IOManager::ProjectDirectory.lexically_normal().filename()) : IOManager::ProjectName;
		if (name.empty())
		{
			name = ToUtf8(fs::path(IOManager::ProjectDirectory).parent_path().filename());
		}
		m_settings.Name = name.empty() ? "Game" : name;
		const fs::path project = fs::path(IOManager::ProjectDirectory).lexically_normal();
		const fs::path projectFolder = project.has_filename() ? project : project.parent_path();
		m_settings.Output = projectFolder.parent_path() / FromUtf8(m_settings.Name + " Build");
	}
	m_settings.StartScene = IOManager::CurrentSceneName + ".json";
	strncpy_s(m_nameBuffer, m_settings.Name.c_str(), _TRUNCATE);
	strncpy_s(m_outputBuffer, ToUtf8(m_settings.Output).c_str(), _TRUNCATE);
	if (m_finished)
	{
		std::lock_guard lock(m_logMutex);
		m_log.clear();
		m_finished = false;
	}
}

void GameBuilder::Log(const std::string& line)
{
	std::lock_guard lock(m_logMutex);
	m_log.push_back(line);
}

bool GameBuilder::BuildNow(const fs::path& output)
{
	if (m_running)
	{
		Logger::Error("Build Game: a build is already running");
		return false;
	}
	Open();
	m_openRequested = false;
	m_settings.Output = output;
	m_settings.SaveFirst = false;
	const fs::path editorExe = RunningExe();
	const fs::path release = IsDebugBuild() ? ReleaseExeBeside(editorExe) : fs::path();
	m_settings.EngineExe = !release.empty() && m_useRelease ? release : editorExe;
	const std::string problem = Validate();
	if (!problem.empty())
	{
		Logger::Error("Build Game: {}", problem);
		return false;
	}
	{
		std::lock_guard lock(m_logMutex);
		m_log.clear();
	}
	m_running = true;
	Build(m_settings);
	std::lock_guard lock(m_logMutex);
	for (const std::string& line : m_log)
	{
		Logger::Warning("Build Game: {}", line);
	}
	return m_succeeded;
}

std::string GameBuilder::Validate() const
{
	if (Editor::GetInstance()->IsStarted())
	{
		return "Stop the game first";
	}
	if (m_settings.Name.empty() || m_settings.Name.find_first_of("<>:\"/\\|?*") != std::string::npos)
	{
		return "The game's name is used as the exe's name: it can't be empty or contain < > : \" / \\ | ? *";
	}
	if (m_settings.Output.empty() || !m_settings.Output.is_absolute())
	{
		return "Pick the folder to build into";
	}
	if (IsInside(m_settings.Output, IOManager::ProjectDirectory) || IsInside(IOManager::ProjectDirectory, m_settings.Output))
	{
		return "The build folder can't be inside the project (the editor would load the copy as more assets)";
	}
	std::error_code error;
	if (fs::exists(m_settings.Output, error) && !fs::is_empty(m_settings.Output, error) && !fs::exists(m_settings.Output / LaunchFile, error))
	{
		return "The folder isn't empty and isn't an earlier build: pick an empty or new folder";
	}
	if (m_settings.EngineExe.empty() || !fs::exists(m_settings.EngineExe, error))
	{
		return "The engine's exe wasn't found";
	}
	if (m_settings.StartScene.empty())
	{
		return "The project has no scene to start with";
	}
	return std::string();
}

void GameBuilder::StartBuild()
{
	if (m_thread.joinable())
	{
		m_thread.join();
	}
	if (m_settings.SaveFirst)
	{
		Editor::GetInstance()->SaveScene();
	}
	{
		std::lock_guard lock(m_logMutex);
		m_log.clear();
	}
	m_filesDone = 0;
	m_filesTotal = 0;
	m_succeeded = false;
	m_finished = false;
	m_running = true;
	m_thread = std::thread([this, settings = m_settings]() { Build(settings); });
}

void GameBuilder::Build(Settings settings)
{
	try
	{
		const fs::path engineFolder = settings.EngineExe.parent_path();
		const fs::path project = IOManager::ProjectDirectory;
		const fs::path data = settings.Output / DataFolder;
		fs::create_directories(settings.Output);

		// Everything to copy: target -> source
		std::map<fs::path, fs::path> files;
		files[settings.Output / FromUtf8(settings.Name + ".exe")] = settings.EngineExe;

		// The DLLs: every one in the engine's folder, and whatever they import from elsewhere
		std::error_code error;
		std::vector<fs::path> pending = { settings.EngineExe };
		std::set<std::string> seen;
		for (const auto& entry : fs::directory_iterator(engineFolder, error))
		{
			const std::string name = ToLower(ToUtf8(entry.path().filename()));
			if (entry.is_regular_file() && entry.path().extension() == ".dll" && name.find("unittests") == std::string::npos)
			{
				seen.insert(name);
				files[settings.Output / entry.path().filename()] = entry.path();
				pending.push_back(entry.path());
			}
		}
		while (!pending.empty())
		{
			const fs::path module = pending.back();
			pending.pop_back();
			for (const std::string& import : ReadImports(module))
			{
				const std::string lower = ToLower(import);
				if (!seen.insert(lower).second)
				{
					continue;
				}
				const fs::path source = ResolveDll(import, engineFolder);
				if (source.empty())
				{
					continue;
				}
				Log("Needs " + import + " (" + ToUtf8(source.parent_path()) + ")");
				files[settings.Output / source.filename()] = source;
				pending.push_back(source);
			}
		}

		// The engine's data beside the exe
		for (const char* folder : { "shaders", "shadercache" })
		{
			for (const auto& entry : fs::recursive_directory_iterator(engineFolder / folder, error))
			{
				if (entry.is_regular_file())
				{
					files[settings.Output / folder / entry.path().lexically_relative(engineFolder / folder)] = entry.path();
				}
			}
		}
		for (const auto& entry : fs::directory_iterator(engineFolder, error))
		{
			const std::string extension = ToLower(entry.path().extension().string());
			if (entry.is_regular_file() && (extension == ".dds" || extension == ".ttf" || extension == ".otf"))
			{
				files[settings.Output / entry.path().filename()] = entry.path();
			}
		}
		if (!fs::exists(engineFolder / "shaders" / "PBR_PS.cso", error))
		{
			Log("Warning: " + ToUtf8(engineFolder / "shaders") + " has no compiled shaders, the game won't start");
		}

		// The project, without what only the editor uses (folders reached through junctions are copied as folders)
		std::set<fs::path> dataFiles;
		for (auto it = fs::recursive_directory_iterator(project, fs::directory_options::follow_directory_symlink | fs::directory_options::skip_permission_denied);
			it != fs::recursive_directory_iterator(); ++it)
		{
			const fs::path relative = it->path().lexically_relative(project);
			if (it.depth() == 0 && IsEditorOnly(ToUtf8(relative)))
			{
				if (it->is_directory())
				{
					it.disable_recursion_pending();
				}
				continue;
			}
			if (it->is_regular_file())
			{
				files[data / relative] = it->path();
				dataFiles.insert(data / relative);
			}
		}

		m_filesTotal = files.size();
		size_t copied = 0;
		for (const auto& [target, source] : files)
		{
			copied += CopyIfChanged(source, target) ? 1 : 0;
			m_filesDone++;
		}

		// Files of assets deleted since the last build would still load
		size_t removed = 0;
		std::vector<fs::path> stale;
		for (const auto& entry : fs::recursive_directory_iterator(data, error))
		{
			if (entry.is_regular_file() && dataFiles.count(entry.path()) == 0)
			{
				stale.push_back(entry.path());
			}
		}
		// DLLs and exes of an earlier build that this one doesn't use (a Debug engine's runtimes, a renamed game)
		for (const auto& entry : fs::directory_iterator(settings.Output, error))
		{
			const std::string extension = ToLower(entry.path().extension().string());
			if (entry.is_regular_file() && (extension == ".dll" || extension == ".exe") && files.count(entry.path()) == 0)
			{
				stale.push_back(entry.path());
			}
		}
		for (const fs::path& file : stale)
		{
			removed += fs::remove(file, error) ? 1 : 0;
		}

		// The copy starts in the chosen scene
		const fs::path description = data / "Project_Description.json";
		Json projectDescription = fs::exists(description) ? Json::ParseFile(description) : Json(Json::Object());
		if (projectDescription.HasError() || !projectDescription.IsObject())
		{
			projectDescription = Json(Json::Object());
		}
		projectDescription.AsObjectRef().insert_or_assign("LastScene", Json(settings.StartScene));
		Json::Serialize(projectDescription, description);

		Json::Object launch;
		launch.insert_or_assign("Project", Json(DataFolder));
		launch.insert_or_assign("Title", Json(settings.Name));
		launch.insert_or_assign("Window", Json(settings.Window));
		launch.insert_or_assign("Width", Json(1280));
		launch.insert_or_assign("Height", Json(720));
		Json::Serialize(Json(launch), settings.Output / LaunchFile);

		Log("Copied " + std::to_string(copied) + " of " + std::to_string(files.size()) + " files (the rest were unchanged), removed " +
			std::to_string(removed) + " old ones");
		Log("Built " + ToUtf8(settings.Output / FromUtf8(settings.Name + ".exe")));
		m_succeeded = true;
	}
	catch (const std::exception& exception)
	{
		Log(std::string("Failed: ") + exception.what());
	}
	m_running = false;
	m_finished = true;
}

void GameBuilder::Update()
{
	if (m_openRequested)
	{
		m_openRequested = false;
		m_open = true;
		ImGui::OpenPopup("Build Game");
	}
	if (!m_open)
	{
		return;
	}
	ImGui::SetNextWindowSize(ImVec2(620.0f, 0.0f), ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal("Build Game", &m_open))
	{
		return;
	}
	const bool running = m_running;
	ImGui::BeginDisabled(running);

	ImGui::TextWrapped("Makes a folder that runs the game without the editor: the game's exe, the engine's files and a copy of the project. "
		"Building into the same folder again only copies what changed.");
	ImGui::Spacing();

	if (ImGui::InputText("Game name", m_nameBuffer, sizeof(m_nameBuffer)))
	{
		m_settings.Name = m_nameBuffer;
	}
	ImGui::SetItemTooltip("The exe's name and the window title");

	const float browseWidth = ImGui::CalcTextSize("Browse...").x + ImGui::GetStyle().FramePadding.x * 2.0f;
	ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - browseWidth - ImGui::GetStyle().ItemInnerSpacing.x);
	if (ImGui::InputText("##Output", m_outputBuffer, sizeof(m_outputBuffer)))
	{
		m_settings.Output = FromUtf8(m_outputBuffer);
	}
	ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
	if (ImGui::Button("Browse..."))
	{
		const fs::path picked = PickFolder(m_settings.Output);
		if (!picked.empty())
		{
			m_settings.Output = picked;
			strncpy_s(m_outputBuffer, ToUtf8(picked).c_str(), _TRUNCATE);
		}
	}
	ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
	ImGui::TextUnformatted("Folder");

	const std::vector<std::string> scenes = ListScenes();
	if (ImGui::BeginCombo("Start scene", m_settings.StartScene.c_str()))
	{
		for (const std::string& scene : scenes)
		{
			if (ImGui::Selectable(scene.c_str(), scene == m_settings.StartScene))
			{
				m_settings.StartScene = scene;
			}
		}
		ImGui::EndCombo();
	}
	if (ImGui::BeginCombo("Window", m_settings.Window.c_str()))
	{
		for (const char* mode : WindowModes)
		{
			if (ImGui::Selectable(mode, m_settings.Window == mode))
			{
				m_settings.Window = mode;
			}
		}
		ImGui::EndCombo();
	}
	ImGui::SetItemTooltip("Fullscreen: a borderless window over the whole monitor. Maximized / Windowed (1280x720): a normal window");
	ImGui::Checkbox("Save the scene first", &m_settings.SaveFirst);
	ImGui::SetItemTooltip("The build copies the project's files on disk, unsaved changes are not in it");

	// The engine: a Debug editor builds with the Release exe when there is one, the game would run several times slower
	const fs::path editorExe = RunningExe();
	const fs::path release = IsDebugBuild() ? ReleaseExeBeside(editorExe) : fs::path();
	m_settings.EngineExe = !release.empty() && m_useRelease ? release : editorExe;
	if (!release.empty())
	{
		ImGui::Checkbox("Use the Release build of the engine", &m_useRelease);
		std::error_code error;
		if (m_useRelease && fs::last_write_time(release, error) < fs::last_write_time(editorExe, error))
		{
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "The Release build is older than this editor, build Release to include recent engine changes");
		}
	}
	else if (IsDebugBuild())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "This editor is a Debug build and there is no Release build: the game will be slow");
	}
	ImGui::TextDisabled("Engine: %s", ToUtf8(m_settings.EngineExe).c_str());
	ImGui::EndDisabled();

	ImGui::Separator();
	const std::string problem = Validate();
	if (!problem.empty() && !running)
	{
		ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", problem.c_str());
	}
	ImGui::BeginDisabled(running || !problem.empty());
	if (ImGui::Button("Build", ImVec2(120.0f, 0.0f)))
	{
		StartBuild();
	}
	ImGui::EndDisabled();
	const fs::path builtExe = m_settings.Output / FromUtf8(m_settings.Name + ".exe");
	if (m_finished && m_succeeded)
	{
		ImGui::SameLine();
		if (ImGui::Button("Run"))
		{
			ShellExecuteW(nullptr, L"open", builtExe.c_str(), nullptr, m_settings.Output.c_str(), SW_SHOWNORMAL);
		}
		ImGui::SameLine();
		if (ImGui::Button("Open Folder"))
		{
			ShellExecuteW(nullptr, L"explore", m_settings.Output.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		}
	}
	ImGui::SameLine();
	ImGui::BeginDisabled(running);
	if (ImGui::Button("Close"))
	{
		m_open = false;
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndDisabled();

	if (running || m_finished)
	{
		const size_t total = m_filesTotal;
		const float progress = total > 0 ? static_cast<float>(m_filesDone) / static_cast<float>(total) : 0.0f;
		const std::string label = running ? (total > 0 ? std::to_string(m_filesDone) + " / " + std::to_string(total) + " files" : std::string("Collecting files...")) :
			m_succeeded ? std::string("Done") : std::string("Failed");
		ImGui::ProgressBar(m_finished ? 1.0f : progress, ImVec2(-1.0f, 0.0f), label.c_str());
		if (ImGui::BeginChild("##BuildLog", ImVec2(0.0f, 140.0f), ImGuiChildFlags_Borders))
		{
			std::lock_guard lock(m_logMutex);
			for (const std::string& line : m_log)
			{
				ImGui::TextWrapped("%s", line.c_str());
			}
		}
		ImGui::EndChild();
	}
	ImGui::EndPopup();
}
