#include "AssetBrowser.h"
#include "Effect.h"
#include <src/IMGUI/imgui.h>
#include <algorithm>
#include <filesystem>
#include <vector>
#include <string>
#include <IOManager.h>
#include <StringUtils.h>
#include <ResourceManager.h>
#include <Texture.h>
#include <Model.h>
#include "iInput.h"
#include "Editor.h"
#include "RenderManager.h"
#include "GuiManager.h"
#include "UndoAssetOperation.h"
#include "EditorUtils.h"
#include "ObjectManager.h"
#include "GameObject.h"
#include "Json.h"
#include "TimeManager.h"
#include <fstream>
#include <sstream>
#include <unordered_set>
namespace fs = std::filesystem;

FileIcon GetFileIcon(ResourceType type)
{
    switch (type)
    {
    case ResourceType::Model:    return { "\xef\x86\xb2", IM_COL32(110, 180, 255, 255) }; // ICON_FA_CUBE
    case ResourceType::Texture:  return { "\xef\x87\x85", IM_COL32(120, 210, 130, 255) }; // ICON_FA_FILE_IMAGE
    case ResourceType::Audio:    return { "\xef\x87\x87", IM_COL32(240, 170, 80, 255) };  // ICON_FA_FILE_AUDIO
    case ResourceType::Scene:    return { "\xef\x95\xbd", IM_COL32(90, 200, 220, 255) };  // ICON_FA_EARTH_AMERICAS
    case ResourceType::Script:   return { "\xef\x87\x89", IM_COL32(240, 220, 90, 255) };  // ICON_FA_FILE_CODE
    case ResourceType::Material: return { "\xef\x94\xbf", IM_COL32(230, 110, 180, 255) }; // ICON_FA_PALETTE
    case ResourceType::Prefab:   return { "\xef\x86\xb3", IM_COL32(170, 130, 255, 255) }; // ICON_FA_CUBES
    case ResourceType::Animation: return { "\xef\x95\x94", IM_COL32(255, 160, 90, 255) }; // ICON_FA_PERSON_WALKING
    case ResourceType::Shader:   return { "\xef\x83\x90", IM_COL32(120, 230, 230, 255) }; // ICON_FA_WAND_MAGIC
    case ResourceType::Effect:   return { "\xef\x81\xad", IM_COL32(255, 150, 90, 255) };  // ICON_FA_FIRE
    default:                     return { "\xef\x85\x9b", IM_COL32(170, 170, 170, 255) }; // ICON_FA_FILE
    }
}

const char* GetResourceTypeName(ResourceType type)
{
    switch (type)
    {
    case ResourceType::Model:    return "Model";
    case ResourceType::Texture:  return "Texture";
    case ResourceType::Audio:    return "Audio";
    case ResourceType::Scene:    return "Scene";
    case ResourceType::Script:   return "Lua Script";
    case ResourceType::Material: return "Material";
    case ResourceType::Prefab:   return "Prefab";
    case ResourceType::Animation: return "Animation";
    case ResourceType::Shader:   return "HLSL Shader";
    case ResourceType::Effect:   return "Effect";
    default:                     return "File";
    }
}

void AssetBrowser::UpdateLayoutSizes(float avail_width)
{
    // Layout: when not stretching: allow extending into right-most spacing.
    LayoutItemSpacing = (float)IconSpacing;
    if (StretchSpacing == false)
        avail_width += floorf(LayoutItemSpacing * 0.5f);

    // Layout: calculate number of icon per line and number of lines
    LayoutItemSize = ImVec2(floorf(IconSize), floorf(IconSize));
    LayoutColumnCount = std::max((int)(avail_width / (LayoutItemSize.x + LayoutItemSpacing)), 1);
    LayoutLineCount = (Items.size() + LayoutColumnCount - 1) / LayoutColumnCount;

    // Layout: when stretching: allocate remaining space to more spacing. Round before division, so item_spacing may be non-integer.
    if (StretchSpacing && LayoutColumnCount > 1)
        LayoutItemSpacing = floorf(avail_width - LayoutItemSize.x * LayoutColumnCount) / LayoutColumnCount;

    LayoutItemStep = ImVec2(LayoutItemSize.x + LayoutItemSpacing, LayoutItemSize.y + LayoutItemSpacing);
    LayoutSelectableSpacing = std::max(floorf(LayoutItemSpacing) - IconHitSpacing, 0.0f);
    LayoutOuterPadding = floorf(LayoutItemSpacing * 0.5f);
}




namespace
{
    constexpr const char* FolderGlyph = "\xef\x81\xbb";     // ICON_FA_FOLDER
    constexpr const char* FolderOpenGlyph = "\xef\x81\xbc"; // ICON_FA_FOLDER_OPEN
    constexpr ImU32 FolderColor = IM_COL32(235, 190, 90, 255);
    // Below the minimum the names no longer fit under the icons
    constexpr float MinIconSize = 32.0f;
    constexpr float MaxIconSize = 256.0f;

    bool IsSameOrInside(const fs::path& path, const fs::path& folder)
    {
        const fs::path relative = path.lexically_normal().lexically_relative(folder.lexically_normal());
        return !relative.empty() && *relative.begin() != "..";
    }

    std::vector<fs::path> GetSubfolders(const fs::path& path)
    {
        std::vector<fs::path> folders;
        std::error_code error;
        for (fs::directory_iterator it(path, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            if (it->is_directory(error))
            {
                folders.push_back(it->path());
            }
        }
        std::sort(folders.begin(), folders.end());
        return folders;
    }

    constexpr const char* ArrowLeftGlyph = "\xef\x81\xa0";  // ICON_FA_ARROW_LEFT
    constexpr const char* ArrowRightGlyph = "\xef\x81\xa1"; // ICON_FA_ARROW_RIGHT
    constexpr const char* SearchGlyph = "\xef\x80\x82";     // ICON_FA_MAGNIFYING_GLASS

    std::string ToLower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    bool ReadFile(const fs::path& path, std::string& contents)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            return false;
        }
        std::stringstream buffer;
        buffer << file.rdbuf();
        contents = buffer.str();
        return true;
    }

    // Replaces every occurrence, returns true when the file changed
    bool ReplaceInFile(const fs::path& path, const std::string& from, const std::string& to)
    {
        std::string contents;
        if (from.empty() || !ReadFile(path, contents) || contents.find(from) == std::string::npos)
        {
            return false;
        }
        for (size_t position = contents.find(from); position != std::string::npos; position = contents.find(from, position + to.size()))
        {
            contents.replace(position, from.size(), to);
        }
        std::ofstream file(path, std::ios::binary);
        file << contents;
        return true;
    }

    // Scenes, prefabs, materials and the project description refer to assets by file name
    bool IsReferenceFile(const fs::path& path)
    {
        const std::string extension = ToLower(path.extension().string());
        return extension == ".json" || extension == ".prefab" || extension == ".material";
    }

    // Scenes find prefab instances by the name of their root object
    bool RenamePrefabInstances(Json& json, const std::string& oldName, const std::string& newName)
    {
        bool changed = false;
        if (json.IsObject())
        {
            Json::Object& object = json.AsObjectRef();
            auto isPrefab = object.find("IsPrefab");
            auto name = object.find("Name");
            if (isPrefab != object.end() && isPrefab->second.IsBool() && isPrefab->second.AsBool() &&
                name != object.end() && name->second.IsString() && name->second.AsString() == oldName)
            {
                name->second = Json(newName);
                changed = true;
            }
            for (auto& [key, value] : object)
            {
                changed |= RenamePrefabInstances(value, oldName, newName);
            }
        }
        else if (json.IsArray())
        {
            for (Json& value : json.AsArrayRef())
            {
                changed |= RenamePrefabInstances(value, oldName, newName);
            }
        }
        return changed;
    }

    // A prefab file stores the prefab root with the name of the file
    void SetPrefabRootName(const fs::path& prefabFile, const std::string& name)
    {
        Json json = Json::ParseFile(prefabFile);
        if (!json.HasError() && json.IsObject())
        {
            json.AsObjectRef().insert_or_assign("Name", Json(name));
            Json::Serialize(json, prefabFile);
        }
    }

    // Shortens text with "..." so it fits the width
    std::string FitText(const std::string& text, float width)
    {
        if (ImGui::CalcTextSize(text.c_str()).x <= width)
        {
            return text;
        }
        std::string fitted = text;
        while (!fitted.empty() && ImGui::CalcTextSize((fitted + "...").c_str()).x > width)
        {
            fitted.pop_back();
            // never cut a utf-8 character in half
            while (!fitted.empty() && (static_cast<unsigned char>(fitted.back()) & 0xC0) == 0x80)
            {
                fitted.pop_back();
            }
        }
        return fitted + "...";
    }

    // Starting point for new scripts, lists the callbacks the engine calls
    std::string ScriptTemplate(const std::string& name)
    {
        return
            "-- " + name + ".lua\n"
            "-- Attach it to an object with a Script component. Every function below is optional,\n"
            "-- see Docs/LuaScripting.md for the full API. This is the object the script runs on.\n"
            "\n"
            "function Start()\n"
            "    -- Called once when the simulation starts or the object is spawned\n"
            "end\n"
            "\n"
            "function Update(dt)\n"
            "    -- Called every frame, dt is the frame time in seconds\n"
            "end\n"
            "\n"
            "function OnContact(other, impulse, position)\n"
            "    -- Physics contact, other is the GameObject that was hit (can be nil)\n"
            "end\n"
            "\n"
            "function OnTriggerEnter(other)\n"
            "    -- other started overlapping a trigger volume (this object is the trigger, or other is)\n"
            "end\n"
            "\n"
            "function OnTriggerStay(other)\n"
            "    -- Every frame while other still overlaps, e.g. other:GetMeshComponent():GetVelocity()\n"
            "end\n"
            "\n"
            "function OnTriggerLeave(other)\n"
            "    -- other stopped overlapping\n"
            "end\n"
            "\n"
            "function OnMessage(name, value, sender)\n"
            "    -- Another script called SendMessage on this object, return anything to answer\n"
            "    return 0\n"
            "end\n";
    }

    // Every delete gets its own folder in the trash, the undo action owns it
    fs::path MakeTrashFolder()
    {
        static int counter = 0;
        std::error_code error;
        const fs::path trashRoot = fs::temp_directory_path(error) / "SpectralTrash";
        if (counter == 0)
        {
            // Trash of editors that crashed or were killed is never cleaned up by its undo actions
            for (fs::directory_iterator it(trashRoot, error), end; !error && it != end; it.increment(error))
            {
                const DWORD processId = static_cast<DWORD>(std::strtoul(it->path().filename().string().c_str(), nullptr, 10));
                HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
                if (process == nullptr)
                {
                    std::error_code ignored;
                    fs::remove_all(it->path(), ignored);
                }
                else
                {
                    CloseHandle(process);
                }
            }
            error.clear();
        }
        const fs::path folder = trashRoot / std::to_string(GetCurrentProcessId()) / std::to_string(counter++);
        fs::remove_all(folder, error);
        fs::create_directories(folder, error);
        return folder;
    }
}

AssetBrowser::AssetBrowser()
{
}

void AssetBrowser::Update()
{
    // Run file operations requested last frame before anything iterates the items or folders
    auto operations = std::move(m_pendingOperations);
    m_pendingOperations.clear();
    for (auto& operation : operations)
    {
        operation();
    }


    // Start in the project folder instead of showing nothing
    std::error_code error;
    if (m_currentOpenFolder.empty() && !IOManager::ProjectDirectory.empty() && fs::is_directory(IOManager::ProjectDirectory, error))
    {
        OpenFolder(IOManager::ProjectDirectory);
    }

    // Files added or removed outside the editor show up without a manual refresh
    m_refreshTimer += TimeManager::GetDeltaTime();
    if (m_refreshTimer > 1.0f)
    {
        m_refreshTimer = 0.0f;
        // Folders made outside the editor show up in the tree too
        m_subfolderCache.clear();
        const auto writeTime = fs::last_write_time(m_currentOpenFolder, error);
        if (!error && writeTime != m_folderWriteTime && m_search[0] == 0 && m_renamePath.empty() && ImGui::GetDragDropPayload() == nullptr)
        {
            RefreshFolder();
        }
    }

    m_focused = false;
    if (ImGui::Begin("Asset Browser", nullptr, ImGuiWindowFlags_MenuBar))
    {
        m_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        // Mouse back and forward buttons
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
        {
            if (ImGui::IsMouseClicked(3)) NavigateHistory(-1);
            if (ImGui::IsMouseClicked(4)) NavigateHistory(1);
        }
        if (m_focused)
        {
            HandleShortcuts();
        }
        if (ImGui::BeginTable("AssetBrowserLayout", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("Folders", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 14.0f);
            ImGui::TableSetupColumn("Assets", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextRow();

            // The tree scrolls on its own, a long tree would otherwise scroll the whole window
            ImGui::TableSetColumnIndex(0);
            if (ImGui::BeginChild("FolderTree", ImVec2(0.0f, 0.0f)))
            {
                FileExplorer();
            }
            ImGui::EndChild();
            ImGui::TableSetColumnIndex(1);
            Assets();

            ImGui::EndTable();
        }
        DeleteConfirmation();
        NewScriptDialog();
    }
    ImGui::End();
}

void AssetBrowser::RefreshFolder()
{
    std::error_code error;
    fs::path folder = m_currentOpenFolder;
    // The open folder may have been moved or deleted
    while (!folder.empty() && !fs::is_directory(folder, error) && folder != folder.parent_path())
    {
        folder = folder.parent_path();
    }
    if (folder.empty() || !IsSameOrInside(folder, IOManager::ProjectDirectory))
    {
        folder = IOManager::ProjectDirectory;
    }
    // Keep what was selected unless something new should be selected
    if (m_selectAfterRefresh.empty())
    {
        m_selectAfterRefresh = GetSelectedPaths();
    }
    OpenFolder(folder, false);
}

std::vector<fs::path> AssetBrowser::GetSelectedPaths()
{
    std::vector<fs::path> paths;
    for (const FileItem* item : GetSelectedItems())
    {
        paths.push_back(item->m_path);
    }
    return paths;
}

bool AssetBrowser::IsProtectedFolder(const fs::path& path) const
{
    // Scenes are loaded from the Scenes folder by name, the project folder holds everything
    const fs::path normal = path.lexically_normal();
    return normal == IOManager::ProjectDirectory.lexically_normal() ||
        normal == (IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder).lexically_normal();
}

std::string AssetBrowser::ValidateRename(const fs::path& path, const std::string& newName) const
{
    if (newName.empty())
    {
        return "Enter a name";
    }
    if (newName.front() == ' ' || newName.back() == ' ' || newName.back() == '.')
    {
        return "The name can not start or end with a space or end with a dot";
    }
    if (newName.find_first_of("\\/:*?\"<>|") != std::string::npos)
    {
        return "A name can not contain \\ / : * ? \" < > |";
    }
    if (IsProtectedFolder(path))
    {
        return "This folder is used by the engine and can not be renamed";
    }
    std::error_code error;
    const bool isFolder = fs::is_directory(path, error);
    if (!isFolder && ToLower(fs::path(newName).extension().string()) != ToLower(path.extension().string()))
    {
        return "Keep the " + path.extension().string() + " extension";
    }
    const std::string oldName = path.filename().string();
    if (newName == oldName)
    {
        return std::string();
    }
    // Only the case changes, the file system sees the same name
    const bool caseOnly = ToLower(newName) == ToLower(oldName);
    if (!caseOnly && fs::exists(path.parent_path() / newName, error))
    {
        return newName + " already exists here";
    }
    if (!isFolder && !caseOnly)
    {
        // Files are found by name anywhere in the project
        for (fs::recursive_directory_iterator it(IOManager::ProjectDirectory, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            if (ToLower(it->path().filename().string()) == ToLower(newName))
            {
                return newName + " already exists in " + it->path().parent_path().lexically_relative(IOManager::ProjectDirectory).string();
            }
        }
    }
    return std::string();
}

bool AssetBrowser::RenameAsset(const fs::path& path, const std::string& newName, bool recordUndo)
{
    const std::string oldName = path.filename().string();
    if (newName == oldName)
    {
        return false;
    }
    const std::string error = ValidateRename(path, newName);
    if (!error.empty())
    {
        Logger::Error("Can not rename {}: {}", oldName, error);
        return false;
    }

    std::error_code fsError;
    const bool isFolder = fs::is_directory(path, fsError);
    const fs::path target = path.parent_path() / newName;
    if (!MovePath(path, target))
    {
        return false;
    }

    size_t updatedFiles = 0;
    if (isFolder)
    {
        if (IsSameOrInside(m_currentOpenFolder, path))
        {
            m_currentOpenFolder = target / m_currentOpenFolder.lexically_relative(path);
        }
    }
    else
    {
        ResourceManager::GetInstance()->RenameResource(oldName, newName);
        ThumbnailManager::Rename(oldName, newName);

        const std::string extension = ToLower(target.extension().string());
        const std::string oldStem = path.stem().string();
        const std::string newStem = target.stem().string();
        const bool isPrefab = extension == ToLower(IOManager::GetResourceData<ResourceType::Prefab>().SpectralExtension);
        const fs::path scenesFolder = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder;

        std::vector<fs::path> scriptsMentioning;
        for (fs::recursive_directory_iterator it(IOManager::ProjectDirectory, fs::directory_options::skip_permission_denied, fsError), end; !fsError && it != end; it.increment(fsError))
        {
            if (!it->is_regular_file(fsError))
            {
                continue;
            }
            const fs::path& file = it->path();
            bool changed = false;
            if (IsReferenceFile(file))
            {
                changed |= ReplaceInFile(file, "\"" + oldName + "\"", "\"" + newName + "\"");
            }
            if (isPrefab && (ToLower(file.extension().string()) == ".prefab" || (ToLower(file.extension().string()) == ".json" && file.parent_path() == scenesFolder)))
            {
                std::string contents;
                if (ReadFile(file, contents) && contents.find("\"" + oldStem + "\"") != std::string::npos)
                {
                    Json json = Json::ParseFile(file);
                    if (!json.HasError() && RenamePrefabInstances(json, oldStem, newStem))
                    {
                        Json::Serialize(json, file);
                        changed = true;
                    }
                }
            }
            if (changed)
            {
                updatedFiles++;
            }
            // Scripts use names in code, changing them automatically is not safe
            if (ToLower(file.extension().string()) == ".lua")
            {
                std::string contents;
                if (ReadFile(file, contents) && (contents.find("\"" + oldStem + "\"") != std::string::npos || contents.find("\"" + oldName + "\"") != std::string::npos))
                {
                    scriptsMentioning.push_back(file);
                }
            }
        }

        if (isPrefab)
        {
            SetPrefabRootName(target, newStem);
            if (auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>(newName, true))
            {
                if (prefab->GetPrefabRoot())
                {
                    prefab->GetPrefabRoot()->SetName(newStem);
                }
                for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
                {
                    if (object->GetPrefab() == prefab)
                    {
                        object->SetName(newStem);
                    }
                }
            }
        }
        if (target.parent_path() == scenesFolder && extension == ".json")
        {
            // The scene's baked GI is found by its name
            const fs::path bakedGI = scenesFolder / (oldStem + ".gi");
            if (fs::exists(bakedGI, fsError) && !fs::exists(scenesFolder / (newStem + ".gi"), fsError))
            {
                fs::rename(bakedGI, scenesFolder / (newStem + ".gi"), fsError);
            }
            const fs::path bakedNavmesh = scenesFolder / (oldStem + ".navmesh");
            if (fs::exists(bakedNavmesh, fsError) && !fs::exists(scenesFolder / (newStem + ".navmesh"), fsError))
            {
                fs::rename(bakedNavmesh, scenesFolder / (newStem + ".navmesh"), fsError);
            }
            if (IOManager::CurrentSceneName == oldStem)
            {
                IOManager::CurrentSceneName = newStem;
            }
        }
        for (const fs::path& script : scriptsMentioning)
        {
            Logger::Error("{} mentions \"{}\", update it by hand", script.lexically_relative(IOManager::ProjectDirectory).string(), oldStem);
        }
    }

    Editor::GetInstance()->DeselectSelectedResource();
    if (recordUndo)
    {
        auto undo = std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{});
        undo->AddRename(path, target);
        Editor::GetInstance()->AddUndoAction(undo);
    }
    Logger::Info("Renamed {} to {}{}", oldName, newName, updatedFiles > 0 ? " and updated " + std::to_string(updatedFiles) + " file(s) that use it" : std::string());
    m_selectAfterRefresh = { target };
    RefreshFolder();
    return true;
}

void AssetBrowser::DuplicateItems(const std::vector<fs::path>& paths)
{
    // File names are unique in the whole project
    std::unordered_set<std::string> usedNames;
    std::error_code error;
    for (fs::recursive_directory_iterator it(IOManager::ProjectDirectory, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
    {
        usedNames.insert(ToLower(it->path().filename().string()));
    }

    auto undo = std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{});
    std::vector<fs::path> created;
    for (const fs::path& path : paths)
    {
        if (fs::is_directory(path, error))
        {
            Logger::Error("Folders can not be duplicated, file names have to be unique in the project");
            continue;
        }
        const std::string stem = path.stem().string();
        const std::string extension = path.extension().string();
        std::string newName = stem + "_Copy" + extension;
        for (int i = 2; usedNames.count(ToLower(newName)); i++)
        {
            newName = stem + "_Copy" + std::to_string(i) + extension;
        }
        usedNames.insert(ToLower(newName));
        const fs::path target = path.parent_path() / newName;
        if (!fs::copy_file(path, target, error))
        {
            Logger::Error("Could not duplicate {}: {}", path.filename().string(), error.message());
            continue;
        }

        // The copy refers to itself by name
        ReplaceInFile(target, "\"" + path.filename().string() + "\"", "\"" + newName + "\"");
        FileItem item(target); // loads models, materials, textures and prefabs
        if (item.m_type == ResourceType::Prefab)
        {
            SetPrefabRootName(target, target.stem().string());
            if (auto prefab = std::dynamic_pointer_cast<Prefab>(item.m_resource))
            {
                prefab->Reload(target);
            }
        }
        else if (item.m_type == ResourceType::Script)
        {
            ResourceManager::GetInstance()->GetResource<Script>(target);
        }
        else if (item.m_type == ResourceType::Audio)
        {
            ResourceManager::GetInstance()->GetResource<AudioSource>(target, true);
        }
        undo->AddCreatedFile(target);
        created.push_back(target);
    }
    if (!created.empty())
    {
        Editor::GetInstance()->AddUndoAction(undo);
        m_selectAfterRefresh = created;
        RefreshFolder();
    }
}

void AssetBrowser::BeginRename(const fs::path& path, bool inTree)
{
    if (IsProtectedFolder(path))
    {
        Logger::Error("{} is used by the engine and can not be renamed", path.filename().string());
        return;
    }
    std::error_code error;
    const std::string name = fs::is_directory(path, error) ? path.filename().string() : path.stem().string();
    strncpy_s(m_renameBuffer, name.c_str(), _TRUNCATE);
    m_renamePath = path;
    // A folder is in the tree and the grid, two name fields would end the rename right away
    m_renameInTree = inTree;
    m_renameFocus = true;
    m_renameValidated.clear();
    m_renameError.clear();
}

void AssetBrowser::DrawRenameField(float width)
{
    std::error_code error;
    const std::string extension = fs::is_directory(m_renamePath, error) ? std::string() : m_renamePath.extension().string();
    const bool justStarted = m_renameFocus;
    if (m_renameFocus)
    {
        ImGui::SetKeyboardFocusHere();
        m_renameFocus = false;
    }
    ImGui::SetNextItemWidth(width);
    const bool enter = ImGui::InputText("##Rename", m_renameBuffer, sizeof(m_renameBuffer), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

    // The extension is kept, only the name is edited
    const std::string newName = std::string(m_renameBuffer) + extension;
    if (newName != m_renameValidated)
    {
        m_renameValidated = newName;
        m_renameError = ValidateRename(m_renamePath, newName);
    }
    if (!m_renameError.empty())
    {
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + 2.0f));
        ImGui::BeginTooltip();
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", m_renameError.c_str());
        ImGui::EndTooltip();
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        m_renamePath.clear();
        return;
    }
    // Enter or clicking somewhere else finishes the rename, like the file explorer
    if (enter || (!justStarted && !ImGui::IsItemActive()))
    {
        if (!m_renameError.empty())
        {
            if (enter)
            {
                m_renameFocus = true; // keep editing until the name works
                return;
            }
            m_renamePath.clear();
            return;
        }
        if (newName != m_renamePath.filename().string())
        {
            QueueOperation([this, path = m_renamePath, newName]() { RenameAsset(path, newName); });
        }
        m_renamePath.clear();
    }
}

void AssetBrowser::NavigateHistory(int direction)
{
    std::error_code error;
    for (int index = m_historyIndex + direction; index >= 0 && index < static_cast<int>(m_history.size()); index += direction)
    {
        // Folders that were moved or deleted since are skipped
        if (fs::is_directory(m_history[index], error))
        {
            m_historyIndex = index;
            m_search[0] = 0;
            const fs::path folder = m_history[index];
            QueueOperation([this, folder]() { OpenFolder(folder, false); });
            return;
        }
    }
}

void AssetBrowser::HandleShortcuts()
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || !m_renamePath.empty())
    {
        return;
    }
    const auto selected = GetSelectedItems();
    if (ImGui::IsKeyPressed(ImGuiKey_F2, false) && selected.size() == 1)
    {
        BeginRename(selected.front()->m_path);
    }
    if ((ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) && selected.size() == 1)
    {
        const FileItem* item = selected.front();
        if (item->m_isFolder)
        {
            m_search[0] = 0;
            QueueOperation([this, folder = item->m_path]() { OpenFolder(folder); });
        }
        else
        {
            Editor::GetInstance()->OpenAsset(item->m_path, item->m_type, item->m_resource);
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) && m_search[0] == 0 && m_currentOpenFolder != IOManager::ProjectDirectory)
    {
        QueueOperation([this, parent = m_currentOpenFolder.parent_path()]() { OpenFolder(parent); });
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && !selected.empty())
    {
        QueueOperation([this, paths = GetSelectedPaths()]() { DuplicateItems(paths); });
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false))
    {
        m_focusSearch = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false))
    {
        QueueOperation([this]() { RefreshFolder(); });
    }
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false))
    {
        NavigateHistory(-1);
    }
    if (io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_RightArrow, false))
    {
        NavigateHistory(1);
    }
}

std::vector<FileItem*> AssetBrowser::GetSelectedItems()
{
    std::vector<FileItem*> result;

    void* it = nullptr;
    ImGuiID id = 0;

    while (Selection.GetNextSelectedItem(&it, &id))
    {
        auto itIndex = ImGuiIdToIndex.find(id);
        if (itIndex != ImGuiIdToIndex.end())
        {
            result.push_back(&Items[itIndex->second]);
        }
    }

    return result;
}

bool AssetBrowser::MovePath(const fs::path& from, const fs::path& to)
{
    std::error_code error;
    fs::create_directories(to.parent_path(), error);
    error.clear();
    fs::rename(from, to, error);
    if (error)
    {
        // Rename does not work across drives, the trash may be on another one
        error.clear();
        fs::copy(from, to, fs::copy_options::recursive, error);
        if (error)
        {
            Logger::Error("Failed to move {} to {}: {}", from.string(), to.string(), error.message());
            std::error_code ignored;
            fs::remove_all(to, ignored);
            return false;
        }
        fs::remove_all(from, error);
    }
    ResourceManager::GetInstance()->OnPathMoved(from, to);
    return true;
}

void AssetBrowser::RequestDelete(std::vector<fs::path> paths)
{
    paths.erase(std::remove_if(paths.begin(), paths.end(), [this](const fs::path& path)
    {
        if (IsProtectedFolder(path))
        {
            Logger::Error("{} is used by the engine and can not be deleted", path.filename().string());
            return true;
        }
        return false;
    }), paths.end());
    if (paths.empty())
    {
        return;
    }
    m_pendingDelete = std::move(paths);
    m_openDeletePopup = true;
}

void AssetBrowser::DeletePaths(const std::vector<fs::path>& paths)
{
    const fs::path trash = MakeTrashFolder();
    std::vector<UndoAssetOperation::Move> moves;
    for (size_t i = 0; i < paths.size(); i++)
    {
        // Numbered sub folders keep files with the same name from different folders apart
        const fs::path target = trash / std::to_string(i) / paths[i].filename();
        if (MovePath(paths[i], target))
        {
            moves.push_back({ paths[i], target });
        }
    }
    if (moves.empty())
    {
        std::error_code error;
        fs::remove_all(trash, error);
        return;
    }

    Editor::GetInstance()->DeselectSelectedResource();
    Editor::GetInstance()->AddUndoAction(std::make_shared<UndoAssetOperation>(moves, trash));
    Logger::Info("Deleted {} item(s), Ctrl+Z to undo", moves.size());
    Selection.Clear();
    RefreshFolder();
}

void AssetBrowser::MoveItems(const std::vector<fs::path>& paths, const fs::path& folder)
{
    std::vector<UndoAssetOperation::Move> moves;
    for (const auto& path : paths)
    {
        if (path.parent_path() == folder)
        {
            continue; // already there
        }
        if (IsProtectedFolder(path))
        {
            Logger::Error("{} is used by the engine and can not be moved", path.filename().string());
            continue;
        }
        const fs::path scenesFolder = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder;
        if (path.parent_path() == scenesFolder && ToLower(path.extension().string()) == ".json")
        {
            Logger::Error("Scenes are loaded from the {} folder, {} can not be moved", scenesFolder.filename().string(), path.filename().string());
            continue;
        }
        if (IsSameOrInside(folder, path))
        {
            Logger::Error("Can not move {} into itself", path.filename().string());
            continue;
        }
        const fs::path target = folder / path.filename();
        std::error_code error;
        if (fs::exists(target, error))
        {
            Logger::Error("Can not move {}, {} already exists", path.filename().string(), target.string());
            continue;
        }
        if (MovePath(path, target))
        {
            moves.push_back({ path, target });
            // Follow the open folder when it was moved
            if (IsSameOrInside(m_currentOpenFolder, path))
            {
                m_currentOpenFolder = target / m_currentOpenFolder.lexically_relative(path);
            }
        }
    }
    if (!moves.empty())
    {
        Editor::GetInstance()->AddUndoAction(std::make_shared<UndoAssetOperation>(moves));
        Selection.Clear();
        RefreshFolder();
    }
}

void AssetBrowser::CreateFolder(const fs::path& parent)
{
    std::error_code error;
    fs::path folder = parent / "New Folder";
    for (int i = 1; fs::exists(folder, error); i++)
    {
        folder = parent / ("New Folder " + std::to_string(i));
    }
    if (!fs::create_directories(folder, error))
    {
        Logger::Error("Failed to create folder {}: {}", folder.string(), error.message());
        return;
    }
    Editor::GetInstance()->AddUndoAction(std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{}, fs::path(), std::vector<fs::path>{ folder }));
    m_selectAfterRefresh = { folder };
    RefreshFolder();
    // Name it right away, like the file explorer
    if (parent == m_currentOpenFolder)
    {
        BeginRename(folder);
    }
}

void AssetBrowser::SetDragPayload(std::vector<FileItem> items)
{
    // The payload is a copy of the items, they have to outlive the drag
    SelectedItems = std::move(items);
    ImGui::SetDragDropPayload("ASSETS_BROWSER_ITEMS", SelectedItems.data(), sizeof(FileItem) * SelectedItems.size());
}

void AssetBrowser::AcceptAssetDrop(const fs::path& folder)
{
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSETS_BROWSER_ITEMS"))
        {
            std::vector<fs::path> paths;
            const size_t count = payload->DataSize / sizeof(FileItem);
            const FileItem* items = static_cast<const FileItem*>(payload->Data);
            for (size_t i = 0; i < count; i++)
            {
                paths.push_back(items[i].m_path);
            }
            QueueOperation([this, paths, folder]() { MoveItems(paths, folder); });
        }
        ImGui::EndDragDropTarget();
    }
}

bool AssetBrowser::IsFolderClicked(const fs::path& folder)
{
    // Folders open on release, opening on press would switch the grid away while a folder is dragged out of the tree
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
    {
        m_pressedFolder = folder;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const bool clicked = m_pressedFolder == folder && ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left)
        && io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] < io.MouseDragThreshold * io.MouseDragThreshold;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && m_pressedFolder == folder)
    {
        m_pressedFolder.clear();
    }
    return clicked;
}

void AssetBrowser::FileExplorer()
{
    const fs::path& root = IOManager::ProjectDirectory;
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (m_currentOpenFolder == root && m_search[0] == 0)
    {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    const bool open = ImGui::TreeNodeEx("##ProjectRoot", flags, "%s  %s", FolderOpenGlyph, root.filename().string().c_str());
    AcceptAssetDrop(root);
    if (IsFolderClicked(root))
    {
        m_search[0] = 0;
        QueueOperation([this, root]() { OpenFolder(root); });
    }
    if (ImGui::BeginPopupContextItem())
    {
        if (ImGui::MenuItem("New Folder"))
        {
            QueueOperation([this, root]() { CreateFolder(root); });
        }
        if (ImGui::MenuItem("Show in Explorer"))
        {
            EditorUtils::ShowInExplorer(root);
        }
        ImGui::EndPopup();
    }
    if (open)
    {
        FolderTree(root);
        ImGui::TreePop();
    }
    m_revealCurrentFolder = false;
}

const std::vector<fs::path>& AssetBrowser::Subfolders(const fs::path& path)
{
    // std::map keeps references valid while the tree recursion adds entries
    auto it = m_subfolderCache.find(path);
    if (it == m_subfolderCache.end())
    {
        it = m_subfolderCache.emplace(path, GetSubfolders(path)).first;
    }
    return it->second;
}

void AssetBrowser::FolderTree(const fs::path& path)
{
    for (const fs::path& folder : Subfolders(path))
    {
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
        if (Subfolders(folder).empty())
        {
            flags |= ImGuiTreeNodeFlags_Leaf;
        }
        const bool isCurrent = m_currentOpenFolder == folder && m_search[0] == 0;
        if (isCurrent)
        {
            flags |= ImGuiTreeNodeFlags_Selected;
        }
        // Open the way down to the folder shown in the grid
        if (m_revealCurrentFolder && m_currentOpenFolder != folder && IsSameOrInside(m_currentOpenFolder, folder))
        {
            ImGui::SetNextItemOpen(true);
        }

        // Keep the folder name as ID so the icon can change without losing the open state
        const std::string folderName = folder.filename().string();
        const bool wasOpen = ImGui::GetStateStorage()->GetInt(ImGui::GetID(folderName.c_str()), 0) != 0;
        const char* folderIcon = (wasOpen && !(flags & ImGuiTreeNodeFlags_Leaf)) ? FolderOpenGlyph : FolderGlyph;

        const bool renaming = m_renameInTree && m_renamePath == folder;
        bool open = false;
        if (renaming)
        {
            open = ImGui::TreeNodeEx(folderName.c_str(), flags | ImGuiTreeNodeFlags_AllowOverlap, "%s", folderIcon);
            ImGui::SameLine();
            DrawRenameField(std::max(80.0f, ImGui::GetContentRegionAvail().x));
        }
        else
        {
            open = ImGui::TreeNodeEx(folderName.c_str(), flags, "%s  %s", folderIcon, folderName.c_str());
            if (isCurrent && m_revealCurrentFolder && !ImGui::IsItemVisible())
            {
                ImGui::SetScrollHereY(0.5f);
            }

            if (ImGui::BeginDragDropSource())
            {
                if (ImGui::GetDragDropPayload() == nullptr)
                {
                    SetDragPayload({ FileItem(folder) });
                }
                ImGui::Text("%s  %s", FolderGlyph, folderName.c_str());
                ImGui::EndDragDropSource();
            }
            AcceptAssetDrop(folder);

            if (IsFolderClicked(folder))
            {
                m_search[0] = 0;
                QueueOperation([this, folder]() { OpenFolder(folder); });
            }
            if (ImGui::BeginPopupContextItem())
            {
                const bool isProtected = IsProtectedFolder(folder);
                if (ImGui::MenuItem("Open"))
                {
                    m_search[0] = 0;
                    QueueOperation([this, folder]() { OpenFolder(folder); });
                }
                if (ImGui::MenuItem("New Folder"))
                {
                    QueueOperation([this, folder]() { CreateFolder(folder); });
                }
                if (ImGui::MenuItem("Rename", "F2", false, !isProtected))
                {
                    BeginRename(folder, true);
                }
                if (ImGui::MenuItem("Show in Explorer"))
                {
                    EditorUtils::ShowInExplorer(folder);
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Delete", nullptr, false, !isProtected))
                {
                    RequestDelete({ folder });
                }
                if (isProtected)
                {
                    ImGui::TextDisabled("Used by the engine, can not be renamed or deleted");
                }
                ImGui::EndPopup();
            }
        }

        if (open)
        {
            FolderTree(folder);
            ImGui::TreePop();
        }
    }
}

void AssetBrowser::Breadcrumbs()
{
    const fs::path& root = IOManager::ProjectDirectory;
    std::vector<fs::path> segments;
    for (fs::path folder = m_currentOpenFolder; IsSameOrInside(folder, root); folder = folder.parent_path())
    {
        segments.push_back(folder);
        if (folder == root || folder == folder.parent_path())
        {
            break;
        }
    }
    std::reverse(segments.begin(), segments.end());

    // Back and forward through the folders that were opened
    ImGui::BeginDisabled(m_historyIndex <= 0);
    if (ImGui::SmallButton((std::string(ArrowLeftGlyph) + "##Back").c_str()))
    {
        NavigateHistory(-1);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    {
        ImGui::SetTooltip("Back (Alt+Left, mouse back button)");
    }
    ImGui::SameLine(0.0f, 2.0f);
    ImGui::BeginDisabled(m_historyIndex + 1 >= static_cast<int>(m_history.size()));
    if (ImGui::SmallButton((std::string(ArrowRightGlyph) + "##Forward").c_str()))
    {
        NavigateHistory(1);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    {
        ImGui::SetTooltip("Forward (Alt+Right, mouse forward button)");
    }
    ImGui::SameLine(0.0f, 2.0f);

    // Up button, also a drop target to move assets one folder up
    const bool atRoot = segments.size() <= 1 || m_search[0] != 0;
    ImGui::BeginDisabled(atRoot);
    if (ImGui::SmallButton("\xef\x81\xa2##Up")) // ICON_FA_ARROW_UP
    {
        const fs::path parent = m_currentOpenFolder.parent_path();
        QueueOperation([this, parent]() { OpenFolder(parent); });
    }
    ImGui::EndDisabled();
    if (!atRoot)
    {
        AcceptAssetDrop(m_currentOpenFolder.parent_path());
    }

    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayNormal))
    {
        ImGui::SetTooltip("Up (Backspace)");
    }

    // Every part of the path can be clicked and dropped on, search results replace the path
    if (m_search[0] != 0)
    {
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::TextDisabled("%d result(s) in the project", static_cast<int>(Items.size()));
        segments.clear();
    }
    for (size_t i = 0; i < segments.size(); i++)
    {
        ImGui::SameLine(0.0f, 4.0f);
        if (i > 0)
        {
            ImGui::TextDisabled("/");
            ImGui::SameLine(0.0f, 4.0f);
        }
        const fs::path segment = segments[i];
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::SmallButton(segment.filename().string().c_str()))
        {
            QueueOperation([this, segment]() { OpenFolder(segment); });
        }
        AcceptAssetDrop(segment);
        ImGui::PopID();
    }

    // Search box on the right
    const float searchWidth = 200.0f;
    ImGui::SameLine();
    const float available = ImGui::GetContentRegionAvail().x;
    if (available > searchWidth)
    {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + available - searchWidth);
    }
    if (m_focusSearch)
    {
        ImGui::SetKeyboardFocusHere();
        m_focusSearch = false;
    }
    ImGui::SetNextItemWidth(std::min(searchWidth, std::max(available, 80.0f)));
    if (ImGui::InputTextWithHint("##Search", (std::string(SearchGlyph) + " Search project (Ctrl+F)").c_str(), m_search, sizeof(m_search), ImGuiInputTextFlags_EscapeClearsAll))
    {
        QueueOperation([this]() { OpenFolder(m_currentOpenFolder, false); });
    }
}

void AssetBrowser::DeleteConfirmation()
{
    if (m_openDeletePopup)
    {
        ImGui::OpenPopup("Delete assets?");
        m_openDeletePopup = false;
    }

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Delete assets?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("Delete %d item(s)?", static_cast<int>(m_pendingDelete.size()));
        ImGui::Spacing();

        constexpr size_t maxListed = 10;
        for (size_t i = 0; i < m_pendingDelete.size() && i < maxListed; i++)
        {
            std::error_code error;
            const bool isFolder = fs::is_directory(m_pendingDelete[i], error);
            if (isFolder)
            {
                size_t fileCount = 0;
                for (fs::recursive_directory_iterator it(m_pendingDelete[i], error), end; !error && it != end; it.increment(error))
                {
                    fileCount += it->is_regular_file(error) ? 1 : 0;
                }
                ImGui::BulletText("%s  %s  (folder, %d files)", FolderGlyph, m_pendingDelete[i].filename().string().c_str(), static_cast<int>(fileCount));
            }
            else
            {
                ImGui::BulletText("%s", m_pendingDelete[i].filename().string().c_str());
            }
        }
        if (m_pendingDelete.size() > maxListed)
        {
            ImGui::TextDisabled("...and %d more", static_cast<int>(m_pendingDelete.size() - maxListed));
        }

        ImGui::Spacing();
        ImGui::TextDisabled("You can undo this with Ctrl+Z");
        ImGui::Separator();

        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(170, 50, 45, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(200, 65, 55, 255));
        const bool confirm = ImGui::Button("Delete", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        const bool cancel = ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape);

        if (confirm)
        {
            const auto paths = m_pendingDelete;
            QueueOperation([this, paths]() { DeletePaths(paths); });
        }
        if (confirm || cancel)
        {
            m_pendingDelete.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

std::string AssetBrowser::ValidateScriptName(const std::string& name, const std::string& extension)
{
    if (name.empty())
    {
        return "Enter a name";
    }
    for (char c : name)
    {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
        {
            return "Use letters, numbers, - and _ only";
        }
    }
    // Scripts and shaders are found by file name anywhere in the project, the name has to be unique
    const std::string filename = name + extension;
    std::error_code error;
    for (fs::recursive_directory_iterator it(IOManager::ProjectDirectory, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
    {
        if (StringUtils::StringEqualsCaseInsensitive(it->path().filename().string(), filename))
        {
            return filename + " already exists in " + it->path().parent_path().lexically_relative(IOManager::ProjectDirectory).string();
        }
    }
    return std::string();
}

void AssetBrowser::CreateScript(const fs::path& folder, const std::string& name, bool openInEditor)
{
    const fs::path path = folder / (name + ".lua");
    {
        std::ofstream file(path, std::ios::binary);
        if (!file)
        {
            Logger::Error("Could not create {}", path.string());
            return;
        }
        file << ScriptTemplate(name);
    }

    // Registered right away so Script components can pick it
    ResourceManager::GetInstance()->GetResource<Script>(path);

    auto undo = std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{});
    undo->AddCreatedFile(path);
    Editor::GetInstance()->AddUndoAction(undo);

    m_selectAfterRefresh = { path };
    RefreshFolder();
    if (openInEditor)
    {
        EditorUtils::OpenWithDefaultApp(path, true);
    }
    Logger::Info("Created script {}", path.filename().string());
}

namespace
{
    // File names are unique in the whole project, files that are not loaded count too. "Base.ext", "Base 1.ext"...
    std::string UniqueProjectFileName(const std::string& base, const std::string& extension)
    {
        std::unordered_set<std::string> usedNames;
        std::error_code error;
        for (fs::recursive_directory_iterator it(IOManager::ProjectDirectory, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            usedNames.insert(ToLower(it->path().filename().string()));
        }
        std::string name = base + extension;
        for (int i = 1; usedNames.count(ToLower(name)); i++)
        {
            name = base + " " + std::to_string(i) + extension;
        }
        return name;
    }
}

void AssetBrowser::CreateMaterial(const fs::path& folder, std::shared_ptr<Shader> shader)
{
    std::error_code error;
    const std::string extension = IOManager::GetResourceData<ResourceType::Material>().SpectralExtension;
    const std::string base = shader ? fs::path(shader->GetFilename()).stem().string() + " Material" : "New Material";
    std::string materialName = UniqueProjectFileName(base, extension);
    for (int i = 1; ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialName, true); i++)
    {
        materialName = base + " " + std::to_string(i) + extension;
    }

    const fs::path path = folder / materialName;
    auto material = std::make_shared<DefaultMaterial>();
    material->m_filename = materialName;
    material->SetPath(path);
    if (shader)
    {
        // The shader's texture slots start empty (white, flat normals), filled in the material editor
        material->SetShader(shader);
    }
    else
    {
        material->SetTexture(0, ResourceManager::GetInstance()->GetResource<Texture>("TemplateGrid_albedo.bmp", true));
        material->SetTexture(1, ResourceManager::GetInstance()->GetResource<Texture>("TemplateGrid_normal.bmp", true));
    }
    material->Save();
    if (!fs::exists(path, error))
    {
        Logger::Error("Could not create {}", path.string());
        return;
    }

    auto undo = std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{});
    undo->AddCreatedFile(path);
    Editor::GetInstance()->AddUndoAction(undo);

    // Selecting it in the refreshed folder loads it from the file
    m_selectAfterRefresh = { path };
    RefreshFolder();
}

void AssetBrowser::CreateShader(const fs::path& folder, const std::string& name, bool openInEditor, bool terrain)
{
    const fs::path path = folder / (name + ".hlsl");
    {
        std::ofstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            Logger::Error("Could not create {}", path.string());
            return;
        }
        file << (terrain ? Shader::TerrainTemplateSource() : Shader::TemplateSource());
    }

    auto undo = std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{});
    undo->AddCreatedFile(path);
    Editor::GetInstance()->AddUndoAction(undo);

    m_selectAfterRefresh = { path };
    RefreshFolder();
    // Edited in a text editor, every save is compiled and shown right away (Shader::HotReload)
    if (openInEditor)
    {
        EditorUtils::OpenWithDefaultApp(path, true);
    }
    Logger::Info("Created shader {}", path.filename().string());
}

void AssetBrowser::NewScriptDialog()
{
    if (m_openNewScriptPopup)
    {
        m_openNewScriptPopup = false;
        m_newScriptFolder = m_currentOpenFolder.empty() ? IOManager::ProjectDirectory : m_currentOpenFolder;
        // A free default name, NewScript, NewScript1...
        const std::string base = m_newFileIsShader ? (m_newShaderIsTerrain ? "NewTerrainShader" : "NewShader") : "NewScript";
        const std::string extension = m_newFileIsShader ? ".hlsl" : ".lua";
        std::string name = base;
        for (int i = 1; !ValidateScriptName(name, extension).empty() && i < 1000; i++)
        {
            name = base + std::to_string(i);
        }
        strncpy_s(m_newScriptName, name.c_str(), _TRUNCATE);
        m_validatedScriptName.clear();
        ImGui::OpenPopup(m_newFileIsShader ? "New HLSL Shader" : "New Lua Script");
    }

    const bool shader = m_newFileIsShader;
    const char* extension = shader ? ".hlsl" : ".lua";
    const size_t extensionLength = strlen(extension);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(shader ? "New HLSL Shader" : "New Lua Script", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextDisabled("In %s", m_newScriptFolder.lexically_relative(IOManager::ProjectDirectory.parent_path()).string().c_str());
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(260.0f);
        const bool enterPressed = ImGui::InputText("##ScriptName", m_newScriptName, sizeof(m_newScriptName), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", extension);

        // Accept "Name.lua" / "Name.hlsl" as well
        std::string name = m_newScriptName;
        if (name.size() > extensionLength && StringUtils::StringEqualsCaseInsensitive(name.substr(name.size() - extensionLength), extension))
        {
            name.resize(name.size() - extensionLength);
        }
        // Scanning the project is only needed when the name changes
        if (name != m_validatedScriptName)
        {
            m_validatedScriptName = name;
            m_scriptNameError = ValidateScriptName(name, extension);
        }
        if (!m_scriptNameError.empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", m_scriptNameError.c_str());
        }

        ImGui::Checkbox("Open in code editor", &m_openScriptAfterCreate);
        ImGui::Separator();

        const bool valid = m_scriptNameError.empty();
        ImGui::BeginDisabled(!valid);
        const bool create = ImGui::Button("Create", ImVec2(120.0f, 0.0f)) || (enterPressed && valid);
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool cancel = ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape);

        if (create)
        {
            QueueOperation([this, folder = m_newScriptFolder, name, open = m_openScriptAfterCreate, shader, terrain = m_newShaderIsTerrain]()
            {
                if (shader)
                {
                    CreateShader(folder, name, open, terrain);
                }
                else
                {
                    CreateScript(folder, name, open);
                }
            });
        }
        if (create || cancel)
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void AssetBrowser::OpenFolder(const std::filesystem::path& folder, bool recordHistory)
{
    if (folder != m_currentOpenFolder)
    {
        m_revealCurrentFolder = true;
    }
    if (recordHistory && (m_historyIndex < 0 || m_history[m_historyIndex] != folder))
    {
        m_history.resize(m_historyIndex + 1);
        m_history.push_back(folder);
        m_historyIndex = static_cast<int>(m_history.size()) - 1;
    }

    m_currentOpenFolder = folder;
    m_subfolderCache.clear();
    Items.clear();
    ImGuiIdToIndex.clear();
    Selection.Clear();
    m_renamePath.clear();

    std::error_code error;
    m_folderWriteTime = fs::last_write_time(folder, error);

    std::vector<fs::path> entries;
    if (m_search[0] != 0)
    {
        // Search the whole project, folders first
        const std::string query = ToLower(m_search);
        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(IOManager::ProjectDirectory, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            if (ToLower(it->path().filename().string()).find(query) == std::string::npos)
            {
                continue;
            }
            (it->is_directory(error) ? entries : files).push_back(it->path());
            if (entries.size() + files.size() >= 1000)
            {
                break;
            }
        }
        std::sort(entries.begin(), entries.end());
        std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) { return ToLower(a.filename().string()) < ToLower(b.filename().string()); });
        entries.insert(entries.end(), files.begin(), files.end());
    }
    else
    {
        // Folders first, then files, both sorted by name
        std::vector<fs::path> files;
        for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            if (it->is_regular_file(error))
            {
                files.push_back(it->path());
            }
        }
        std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) { return ToLower(a.filename().string()) < ToLower(b.filename().string()); });
        entries = GetSubfolders(folder);
        entries.insert(entries.end(), files.begin(), files.end());
    }

    for (const auto& entry : entries)
    {
        FileItem fileItem(entry);
        ImGuiIdToIndex.emplace(fileItem.m_ID, static_cast<unsigned int>(Items.size()));
        if (std::find(m_selectAfterRefresh.begin(), m_selectAfterRefresh.end(), entry) != m_selectAfterRefresh.end())
        {
            Selection.SetItemSelected(fileItem.m_ID, true);
        }
        Items.push_back(std::move(fileItem));
    }
    m_selectAfterRefresh.clear();
}

void AssetBrowser::Assets()
{

    // Menu bar
    if (ImGui::BeginMenuBar())
    {

        if (ImGui::BeginMenu("Edit"))
        {
            if (ImGui::MenuItem("New Lua Script"))
            {
                m_openNewScriptPopup = true;
                m_newFileIsShader = false;
            }
            if (ImGui::MenuItem("New HLSL Shader"))
            {
                m_openNewScriptPopup = true;
                m_newFileIsShader = true;
                m_newShaderIsTerrain = false;
            }
            if (ImGui::MenuItem("New Terrain Shader"))
            {
                m_openNewScriptPopup = true;
                m_newFileIsShader = true;
                m_newShaderIsTerrain = true;
            }
            if (ImGui::MenuItem("New Folder"))
                QueueOperation([this, folder = m_currentOpenFolder]() { CreateFolder(folder); });
            ImGui::Separator();
            if (ImGui::MenuItem("Rename", "F2", false, Selection.Size == 1) && !GetSelectedPaths().empty())
                BeginRename(GetSelectedPaths().front());
            if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, Selection.Size > 0))
                QueueOperation([this, paths = GetSelectedPaths()]() { DuplicateItems(paths); });
            if (ImGui::MenuItem("Delete", "Del", false, Selection.Size > 0))
                DeleteSelectionRequested = true;
            ImGui::Separator();
            if (ImGui::MenuItem("Refresh", "F5"))
                QueueOperation([this]() { RefreshFolder(); });
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Options"))
        {
            ImGui::PushItemWidth(ImGui::GetFontSize() * 10);

            ImGui::SeparatorText("Contents");
            ImGui::Checkbox("Show Type Overlay", &ShowTypeOverlay);

            ImGui::SeparatorText("Selection Behavior");
            ImGui::Checkbox("Allow dragging unselected item", &AllowDragUnselected);
            ImGui::Checkbox("Allow box-selection", &AllowBoxSelect);

            ImGui::SeparatorText("Layout");
            ImGui::SliderFloat("Icon Size", &IconSize, MinIconSize, MaxIconSize, "%.0f");
            ImGui::SliderInt("Icon Spacing", &IconSpacing, 0, 32);
            ImGui::SliderInt("Icon Hit Spacing", &IconHitSpacing, 0, 32);
            ImGui::Checkbox("Stretch Spacing", &StretchSpacing);
            ImGui::PopItemWidth();
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }


    Breadcrumbs();

    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowContentSize(ImVec2(0.0f, LayoutOuterPadding + LayoutLineCount * (LayoutItemSize.y + LayoutItemSpacing)));
    if (ImGui::BeginChild("Assets", ImVec2(0.0f, -ImGui::GetTextLineHeightWithSpacing()), ImGuiChildFlags_None, ImGuiWindowFlags_NoMove))
    {
        ImDrawList* draw_list = ImGui::GetWindowDrawList();

        const float avail_width = ImGui::GetContentRegionAvail().x;
        UpdateLayoutSizes(avail_width);

        // Calculate and store start position.
        ImVec2 start_pos = ImGui::GetCursorScreenPos();
        start_pos = ImVec2(start_pos.x + LayoutOuterPadding, start_pos.y + LayoutOuterPadding);
        ImGui::SetCursorScreenPos(start_pos);

        // Multi-select
        ImGuiMultiSelectFlags ms_flags = ImGuiMultiSelectFlags_ClearOnEscape | ImGuiMultiSelectFlags_ClearOnClickVoid;

        // - Enable box-select (in 2D mode, so that changing box-select rectangle X1/X2 boundaries will affect clipped items)
        if (AllowBoxSelect)
            ms_flags |= ImGuiMultiSelectFlags_BoxSelect2d;

        // - This feature allows dragging an unselected item without selecting it (rarely used)
        if (AllowDragUnselected)
            ms_flags |= ImGuiMultiSelectFlags_SelectOnClickRelease;

        // - Enable keyboard wrapping on X axis
        // (FIXME-MULTISELECT: We haven't designed/exposed a general nav wrapping api yet, so this flag is provided as a courtesy to avoid doing:
        //    ImGui::NavMoveRequestTryWrapping(ImGui::GetCurrentWindow(), ImGuiNavMoveFlags_WrapX);
        // When we finish implementing a more general API for this, we will obsolete this flag in favor of the new system)
        ms_flags |= ImGuiMultiSelectFlags_NavWrapX;

        ImGuiMultiSelectIO* ms_io = ImGui::BeginMultiSelect(ms_flags, Selection.Size, Items.size());

        // Use custom selection adapter: store ID in selection (recommended)
        Selection.UserData = this;
        Selection.AdapterIndexToStorageId = [](ImGuiSelectionBasicStorage* self_, int idx) { AssetBrowser* self = (AssetBrowser*)self_->UserData; return self->Items[idx].m_ID; };
        Selection.ApplyRequests(ms_io);


        // Deleting asks for confirmation first, the selection is only removed once confirmed
        const bool deleteKey = m_focused && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false);
        if ((deleteKey || DeleteSelectionRequested) && Selection.Size > 0)
        {
            std::vector<fs::path> paths;
            for (const FileItem* item : GetSelectedItems())
            {
                paths.push_back(item->m_path);
            }
            RequestDelete(std::move(paths));
        }
        DeleteSelectionRequested = false;
        const int item_curr_idx_to_focus = -1;

        // Push LayoutSelectableSpacing (which is LayoutItemSpacing minus hit-spacing, if we decide to have hit gaps between items)
        // Altering style ItemSpacing may seem unnecessary as we position every items using SetCursorScreenPos()...
        // But it is necessary for two reasons:
        // - Selectables uses it by default to visually fill the space between two items.
        // - The vertical spacing would be measured by Clipper to calculate line height if we didn't provide it explicitly (here we do).
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(LayoutSelectableSpacing, LayoutSelectableSpacing));

        // Rendering parameters
        const bool display_label = (LayoutItemSize.x >= ImGui::CalcTextSize("999").x);

        // Decides between the item and the empty space context menu, items set it again when they are right clicked
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && ImGui::IsWindowHovered())
        {
            m_contextOnItem = false;
        }

        const int column_count = LayoutColumnCount;
        ImGuiListClipper clipper;
        clipper.Begin(LayoutLineCount, LayoutItemStep.y);
        if (item_curr_idx_to_focus != -1)
            clipper.IncludeItemByIndex(item_curr_idx_to_focus / column_count); // Ensure focused item line is not clipped.
        if (ms_io->RangeSrcItem != -1)
            clipper.IncludeItemByIndex((int)ms_io->RangeSrcItem / column_count); // Ensure RangeSrc item line is not clipped.
        while (clipper.Step())
        {
            for (int line_idx = clipper.DisplayStart; line_idx < clipper.DisplayEnd; line_idx++)
            {
                const int item_min_idx_for_current_line = line_idx * column_count;
                const int item_max_idx_for_current_line = std::min((line_idx + 1) * column_count, static_cast<int>(Items.size()));
                for (int item_idx = item_min_idx_for_current_line; item_idx < item_max_idx_for_current_line; ++item_idx)
                {

                    FileItem* item_data = &Items[item_idx];
                    ImGui::PushID((int)item_data->m_ID);

                    // Position item
                    ImVec2 pos = ImVec2(start_pos.x + (item_idx % column_count) * LayoutItemStep.x, start_pos.y + line_idx * LayoutItemStep.y);
                    ImGui::SetCursorScreenPos(pos);

                    ImGui::SetNextItemSelectionUserData(item_idx);
                    bool item_is_selected = Selection.Contains((ImGuiID)item_data->m_ID);
                    const bool renaming = !m_renameInTree && m_renamePath == item_data->m_path;

                    bool item_is_visible = ImGui::IsRectVisible(LayoutItemSize);
                    if (renaming)
                    {
                        ImGui::SetNextItemAllowOverlap(); // the name field sits on top
                    }
                    ImGui::Selectable("", item_is_selected, ImGuiSelectableFlags_None, LayoutItemSize);
                    if (item_data->m_isFolder)
                    {
                        AcceptAssetDrop(item_data->m_path);
                    }
                    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    {
                        if (item_data->m_isFolder)
                        {
                            m_search[0] = 0;
                            QueueOperation([this, folder = item_data->m_path]() { OpenFolder(folder); });
                        }
                        else
                        {
                            Editor::GetInstance()->OpenAsset(item_data->m_path, item_data->m_type, item_data->m_resource);
                        }
                    }
                    // Right click acts on the item under the mouse, like the file explorer
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                    {
                        m_contextOnItem = true;
                        if (!item_is_selected)
                        {
                            Selection.Clear();
                            Selection.SetItemSelected(item_data->m_ID, true);
                            item_is_selected = true;
                        }
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !renaming)
                    {
                        const char* typeName = item_data->m_isFolder ? "Folder" : GetResourceTypeName(item_data->m_type);
                        if (m_search[0] != 0)
                        {
                            ImGui::SetTooltip("%s\n%s\nin %s", item_data->m_filename.c_str(), typeName, item_data->m_path.parent_path().lexically_relative(IOManager::ProjectDirectory.parent_path()).string().c_str());
                        }
                        else
                        {
                            ImGui::SetTooltip("%s\n%s", item_data->m_filename.c_str(), typeName);
                        }
                    }

                    // Update our selection state immediately (without waiting for EndMultiSelect() requests)
                    // because we use this to alter the color of our text/icon.
                    if (ImGui::IsItemToggledSelection())
                    {
                        item_is_selected = !item_is_selected;
                    }

                    // Focus (for after deletion)
                    if (item_curr_idx_to_focus == item_idx)
                        ImGui::SetKeyboardFocusHere(-1);

                    // Drag and drop
                    if (!renaming && ImGui::BeginDragDropSource())
                    {
                        // Create payload with full selection OR single unselected item.
                        // (the later is only possible when using ImGuiMultiSelectFlags_SelectOnClickRelease)
                        if (ImGui::GetDragDropPayload() == NULL)
                        {
                            ImVector<ImGuiID> payload_items;
                            void* it = NULL;
                            ImGuiID id = 0;
                            if (!item_is_selected)
                                payload_items.push_back(item_data->m_ID);
                            else
                                while (Selection.GetNextSelectedItem(&it, &id))
                                    payload_items.push_back(id);
                            std::vector<FileItem> dragged;
                            for (int i = 0; i < payload_items.size(); i++)
                            {
                                dragged.push_back(Items[ImGuiIdToIndex[payload_items[i]]]);
                            }
                            SetDragPayload(std::move(dragged));
                        }

                        if (SelectedItems.size() == 1)
                            ImGui::Text("%s  %s", SelectedItems.front().m_isFolder ? FolderGlyph : GetFileIcon(SelectedItems.front().m_type).Glyph, SelectedItems.front().m_filename.c_str());
                        else
                            ImGui::Text("%d items", static_cast<int>(SelectedItems.size()));

                        ImGui::EndDragDropSource();
                    }

                    // Because we use ImGuiMultiSelectFlags_BoxSelect2d, clipping vertical may occasionally be larger, so we coarse-clip our rendering as well.
                    if (item_is_visible)
                    {
                        // No tile behind the icons, the selectable highlight shows hover and selection
                        const ImVec2 box_min(pos.x, pos.y);
                        const ImVec2 box_max(pos.x + LayoutItemSize.x, pos.y + LayoutItemSize.y);
                        const float label_height = display_label ? ImGui::GetFontSize() + 4.0f : 0.0f;
                        const float pad = std::max(2.0f, floorf(LayoutItemSize.x * 0.04f));
                        // Square area above the label for the icon or preview
                        const float area_width = (box_max.x - box_min.x) - pad * 2.0f;
                        const float area_height = (box_max.y - box_min.y) - label_height - pad;
                        const float side = std::max(1.0f, std::min(area_width, area_height));
                        const ImVec2 area_min(floorf(box_min.x + ((box_max.x - box_min.x) - side) * 0.5f), floorf(box_min.y + pad + (area_height - side) * 0.5f));
                        const ImVec2 area_max(area_min.x + side, area_min.y + side);

                        const FileIcon file_icon = item_data->m_isFolder ? FileIcon{ FolderGlyph, FolderColor } : GetFileIcon(item_data->m_type);
                        bool has_preview = false;
                        if (item_data->m_type == ResourceType::Texture)
                        {
                            // The item loaded the texture already, looking it up by name every frame searches the project when it failed to load
                            auto texture = std::dynamic_pointer_cast<Texture>(item_data->m_resource);
                            if (texture && texture->GetResourceView())
                            {
                                // Keep the aspect ratio, non square textures were stretched
                                ImVec2 image_min = area_min;
                                ImVec2 image_max = area_max;
                                if (texture->GetTexture())
                                {
                                    D3D11_TEXTURE2D_DESC desc;
                                    texture->GetTexture()->GetDesc(&desc);
                                    if (desc.Width > 0 && desc.Height > 0 && desc.Width != desc.Height)
                                    {
                                        const float aspect = static_cast<float>(desc.Width) / static_cast<float>(desc.Height);
                                        const ImVec2 size = aspect > 1.0f ? ImVec2(side, floorf(side / aspect)) : ImVec2(floorf(side * aspect), side);
                                        image_min = ImVec2(floorf(area_min.x + (side - size.x) * 0.5f), floorf(area_min.y + (side - size.y) * 0.5f));
                                        image_max = ImVec2(image_min.x + size.x, image_min.y + size.y);
                                    }
                                }
                                // Dark backdrop so transparent and black textures stand out from the panel
                                draw_list->AddRectFilled(image_min, image_max, IM_COL32(25, 25, 28, 255));
                                draw_list->AddImage(texture->GetResourceView().Get(), image_min, image_max);
                                draw_list->AddRect(image_min, image_max, IM_COL32(0, 0, 0, 120));
                                has_preview = true;
                            }
                        }
                        else if ((item_data->m_type == ResourceType::Material || item_data->m_type == ResourceType::Model || item_data->m_type == ResourceType::Prefab)
                            && item_data->m_thumbnail && item_data->m_thumbnail->HasContent())
                        {
                            draw_list->AddImage(item_data->m_thumbnail->GetSRV(), area_min, area_max);
                            has_preview = true;
                        }

                        if (!has_preview)
                        {
                            // Big centered icon above the label, tinted by type
                            ImFont* icon_font = RenderManager::GetInstance()->GetGuiManager()->GetIconFont();
                            if (icon_font == nullptr)
                                icon_font = ImGui::GetFont();

                            const float icon_size = floorf(side * 0.85f);
                            const ImVec2 glyph_size = icon_font->CalcTextSizeA(icon_size, FLT_MAX, 0.0f, file_icon.Glyph);
                            const ImVec2 icon_pos(
                                floorf(area_min.x + (side - glyph_size.x) * 0.5f),
                                floorf(area_min.y + (side - glyph_size.y) * 0.5f));

                            const ImU32 icon_col = item_is_selected ? IM_COL32(255, 255, 255, 255) : file_icon.Color;
                            draw_list->AddText(icon_font, icon_size, ImVec2(icon_pos.x + 2.0f, icon_pos.y + 2.0f), IM_COL32(0, 0, 0, 90), file_icon.Glyph);
                            draw_list->AddText(icon_font, icon_size, icon_pos, icon_col, file_icon.Glyph);
                        }
                        else if (ShowTypeOverlay)
                        {
                            // Small type badge in the corner of previews
                            const float badge_size = ImGui::GetFontSize();
                            const ImVec2 glyph_size = ImGui::GetFont()->CalcTextSizeA(badge_size, FLT_MAX, 0.0f, file_icon.Glyph);
                            const ImVec2 badge_min(box_max.x - glyph_size.x - 8.0f, box_min.y + 3.0f);
                            const ImVec2 badge_max(box_max.x - 3.0f, badge_min.y + glyph_size.y + 4.0f);
                            draw_list->AddRectFilled(badge_min, badge_max, IM_COL32(20, 20, 20, 170), 3.0f);
                            draw_list->AddText(ImGui::GetFont(), badge_size, ImVec2(badge_min.x + 2.5f, badge_min.y + 2.0f), file_icon.Color, file_icon.Glyph);
                        }
                        // The name field is drawn even without labels, a rename that is never drawn never ends
                        if (display_label || renaming)
                        {
                            const float label_y = box_max.y - label_height + 1.0f;
                            if (renaming)
                            {
                                ImGui::SetCursorScreenPos(ImVec2(box_min.x, label_y - 2.0f));
                                DrawRenameField(std::max(box_max.x - box_min.x, 80.0f));
                            }
                            else
                            {
                                // One centered line, long names end with "..." and are shown in full in the tooltip
                                const std::string label = FitText(item_data->m_filename, (box_max.x - box_min.x) - 4.0f);
                                const float label_width = ImGui::CalcTextSize(label.c_str()).x;
                                const ImU32 label_col = ImGui::GetColorU32(ImGuiCol_Text, item_is_selected ? 1.0f : 0.85f);
                                draw_list->AddText(ImVec2(floorf(box_min.x + ((box_max.x - box_min.x) - label_width) * 0.5f), label_y), label_col, label.c_str());
                            }
                        }
                    }

                    ImGui::PopID();
                }
            }
        }
        clipper.End();
        ImGui::PopStyleVar(); // ImGuiStyleVar_ItemSpacing

        if (Items.empty())
        {
            // Explain how to fill an empty folder
            const char* lines[] = { m_search[0] != 0 ? "Nothing in the project matches the search" : "This folder is empty",
                                    m_search[0] != 0 ? "" : "Drop files here or right click to create assets" };
            float y = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() * 0.4f;
            for (const char* line : lines)
            {
                const float width = ImGui::CalcTextSize(line).x;
                draw_list->AddText(ImVec2(ImGui::GetWindowPos().x + (ImGui::GetWindowWidth() - width) * 0.5f, y), ImGui::GetColorU32(ImGuiCol_TextDisabled), line);
                y += ImGui::GetTextLineHeightWithSpacing();
            }
        }

        // Context menu
        if (ImGui::BeginPopupContextWindow())
        {
            const auto selectedItems = GetSelectedItems();
            if (m_contextOnItem && !selectedItems.empty())
            {
                const bool single = selectedItems.size() == 1;
                bool anyProtected = false;
                bool anyFolder = false;
                for (const FileItem* item : selectedItems)
                {
                    anyProtected |= IsProtectedFolder(item->m_path);
                    anyFolder |= item->m_isFolder;
                }
                if (single && ImGui::MenuItem("Open", "Enter"))
                {
                    const FileItem* item = selectedItems.front();
                    if (item->m_isFolder)
                    {
                        m_search[0] = 0;
                        QueueOperation([this, folder = item->m_path]() { OpenFolder(folder); });
                    }
                    else
                    {
                        Editor::GetInstance()->OpenAsset(item->m_path, item->m_type, item->m_resource);
                    }
                }
                if (single && ImGui::MenuItem("Rename", "F2", false, !anyProtected))
                {
                    BeginRename(selectedItems.front()->m_path);
                }
                if (single)
                {
                    if (auto shader = std::dynamic_pointer_cast<Shader>(selectedItems.front()->m_resource))
                    {
                        if (ImGui::MenuItem("Create Material"))
                        {
                            QueueOperation([this, folder = m_currentOpenFolder, shader]() { CreateMaterial(folder, shader); });
                        }
                    }
                }
                if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !anyFolder))
                {
                    QueueOperation([this, paths = GetSelectedPaths()]() { DuplicateItems(paths); });
                }
                ImGui::Separator();
                if (single && ImGui::MenuItem("Show in Explorer"))
                {
                    EditorUtils::ShowInExplorer(selectedItems.front()->m_path);
                }
                if (ImGui::MenuItem("Copy Name"))
                {
                    std::string names;
                    for (const FileItem* item : selectedItems)
                    {
                        names += (names.empty() ? "" : "\n") + item->m_filename;
                    }
                    ImGui::SetClipboardText(names.c_str());
                }
                if (ImGui::MenuItem("Copy Path"))
                {
                    std::string paths;
                    for (const FileItem* item : selectedItems)
                    {
                        paths += (paths.empty() ? "" : "\n") + item->m_path.string();
                    }
                    ImGui::SetClipboardText(paths.c_str());
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Delete", "Del", false, !anyProtected))
                    DeleteSelectionRequested = true;
                if (anyProtected)
                {
                    ImGui::TextDisabled("The Scenes folder is used by the engine");
                }
            }
            else
            {
                if (ImGui::BeginMenu("Create"))
                {
                    if (ImGui::MenuItem("Material"))
                    {
                        QueueOperation([this, folder = m_currentOpenFolder]() { CreateMaterial(folder); });
                    }
                    if (ImGui::MenuItem("Lua Script"))
                    {
                        m_openNewScriptPopup = true;
                        m_newFileIsShader = false;
                    }
                    if (ImGui::MenuItem("HLSL Shader"))
                    {
                        m_openNewScriptPopup = true;
                        m_newFileIsShader = true;
                        m_newShaderIsTerrain = false;
                    }
                    if (ImGui::MenuItem("Terrain Shader"))
                    {
                        m_openNewScriptPopup = true;
                        m_newFileIsShader = true;
                        m_newShaderIsTerrain = true;
                    }
                    if (ImGui::MenuItem("Folder"))
                    {
                        QueueOperation([this, folder = m_currentOpenFolder]() { CreateFolder(folder); });
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Show in Explorer"))
                {
                    EditorUtils::ShowInExplorer(m_currentOpenFolder);
                }
                if (ImGui::MenuItem("Refresh", "F5"))
                {
                    QueueOperation([this]() { RefreshFolder(); });
                }
            }
            ImGui::EndPopup();
        }

        ms_io = ImGui::EndMultiSelect();
        Selection.ApplyRequests(ms_io);




        // Zooming with CTRL+Wheel
        if (ImGui::IsWindowAppearing())
            ZoomWheelAccum = 0.0f;
        if (ImGui::IsWindowHovered() && io.MouseWheel != 0.0f && ImGui::IsKeyDown(ImGuiMod_Ctrl) && ImGui::IsAnyItemActive() == false)
        {
            ZoomWheelAccum += io.MouseWheel;
            if (fabsf(ZoomWheelAccum) >= 1.0f)
            {
                // Calculate hovered item index from mouse location
                // FIXME: Locking aiming on 'hovered_item_idx' (with a cool-down timer) would ensure zoom keeps on it.
                const float hovered_item_nx = (io.MousePos.x - start_pos.x + LayoutItemSpacing * 0.5f) / LayoutItemStep.x;
                const float hovered_item_ny = (io.MousePos.y - start_pos.y + LayoutItemSpacing * 0.5f) / LayoutItemStep.y;
                const int hovered_item_idx = ((int)hovered_item_ny * LayoutColumnCount) + (int)hovered_item_nx;
                //ImGui::SetTooltip("%f,%f -> item %d", hovered_item_nx, hovered_item_ny, hovered_item_idx); // Move those 4 lines in block above for easy debugging

                // Zoom
                IconSize *= powf(1.1f, (float)(int)ZoomWheelAccum);
                IconSize = std::clamp(IconSize, MinIconSize, MaxIconSize);
                ZoomWheelAccum -= (int)ZoomWheelAccum;
                UpdateLayoutSizes(avail_width);

                // Manipulate scroll to that we will land at the same Y location of currently hovered item.
                // - Calculate next frame position of item under mouse
                // - Set new scroll position to be used in next ImGui::BeginChild() call.
                float hovered_item_rel_pos_y = ((float)(hovered_item_idx / LayoutColumnCount) + fmodf(hovered_item_ny, 1.0f)) * LayoutItemStep.y;
                hovered_item_rel_pos_y += ImGui::GetStyle().WindowPadding.y;
                float mouse_local_y = io.MousePos.y - ImGui::GetWindowPos().y;
                ImGui::SetScrollY(hovered_item_rel_pos_y - mouse_local_y);
            }
        }
    }
    ImGui::EndChild();
    // Dropping on empty space moves into the open folder, e.g. a folder dragged from the tree.
    // Search results come from the whole project, the open folder is not what the user sees.
    if (m_search[0] == 0)
    {
        AcceptAssetDrop(m_currentOpenFolder);
    }

    // Status bar: counts on the left, icon size on the right
    if (Selection.Size > 0)
        ImGui::TextDisabled("%d items, %d selected", static_cast<int>(Items.size()), Selection.Size);
    else
        ImGui::TextDisabled("%d items", static_cast<int>(Items.size()));

    const float sliderWidth = std::min(160.0f, ImGui::GetContentRegionAvail().x * 0.4f);
    const float sizeGlyphWidth = ImGui::CalcTextSize("\xef\x80\x8a").x; // ICON_FA_TABLE_CELLS
    ImGui::SameLine();
    const float available = ImGui::GetContentRegionAvail().x;
    const float statusWidth = sizeGlyphWidth + ImGui::GetStyle().ItemSpacing.x + sliderWidth;
    if (available > statusWidth)
    {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + available - statusWidth);
    }
    ImGui::TextDisabled("\xef\x80\x8a");
    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 0.0f)); // as tall as the text
    ImGui::SetNextItemWidth(sliderWidth);
    ImGui::SliderFloat("##Scale", &IconSize, MinIconSize, MaxIconSize, "%.0f px");
    ImGui::PopStyleVar();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    {
        ImGui::SetTooltip("Icon size (Ctrl+Mouse wheel)");
    }
}

FileItem::FileItem(const std::filesystem::path& filename)
    : m_filename(filename.filename().string())
    , m_path(filename)
{
    // Unique ids, the selection is stored by id
    static unsigned int nextId = 1;
    m_ID = nextId++;

    std::error_code error;
    if (fs::is_directory(filename, error))
    {
        m_isFolder = true;
        m_type = ResourceType::Num;
        return;
    }

    const std::string extension = filename.extension().string();
    m_type = ResourceType::Num;
    for (size_t i = 0; i < static_cast<size_t>(ResourceType::Num); ++i)
    {
        auto& data = IOManager::IOResources[i];
        for (const auto& ext : data.SupportedExtensions)
        {
            if (StringUtils::StringContainsCaseInsensitive(extension, ext))
            {
                m_type = static_cast<ResourceType>(i);
                break;
            }
        }
        if (m_type == ResourceType::Num && !data.SpectralExtension.empty() && StringUtils::StringContainsCaseInsensitive(extension, data.SpectralExtension))
        {
            m_type = static_cast<ResourceType>(i);
            break;
        }
    }

    // Scenes are saved as json in the scene folder
    if (m_type == ResourceType::Num && StringUtils::StringContainsCaseInsensitive(extension, ".json"))
    {
        const auto relativePath = filename.lexically_relative(IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder);
        if (!relativePath.empty() && *relativePath.begin() != "..")
        {
            m_type = ResourceType::Scene;
        }
    }

    // A file that fails to load (broken or unsupported) gets the plain type icon
    if (m_type == ResourceType::Material)
    {
        auto material = ResourceManager::GetInstance()->GetResource<DefaultMaterial>(filename);
        m_resource = material;
        if (material)
        {
            m_thumbnail = ThumbnailManager::GetThumbnail(material.get());
        }
    }
    else if (m_type == ResourceType::Model)
    {
        auto model = ResourceManager::GetInstance()->GetResource<Model>(filename);
        m_resource = model;
        if (model)
        {
            m_thumbnail = ThumbnailManager::GetThumbnail(model.get());
        }
    }
    else if (m_type == ResourceType::Texture)
    {
        m_resource = ResourceManager::GetInstance()->GetResource<Texture>(filename);
    }
    else if (m_type == ResourceType::Animation)
    {
        m_resource = ResourceManager::GetInstance()->GetResource<AnimationClip>(filename);
    }
    else if (m_type == ResourceType::Shader && StringUtils::StringEqualsCaseInsensitive(extension, IOManager::GetResourceData<ResourceType::Shader>().SpectralExtension))
    {
        // .hlsli headers show as shaders but are only compiled as part of one
        m_resource = ResourceManager::GetInstance()->GetResource<Shader>(filename);
    }
    else if (m_type == ResourceType::Effect)
    {
        m_resource = ResourceManager::GetInstance()->GetResource<EffectAsset>(filename);
    }
    else if (m_type == ResourceType::Prefab)
    {
        auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>(filename);
        m_resource = prefab;
        if (prefab)
        {
            m_thumbnail = ThumbnailManager::GetThumbnail(prefab.get());
        }
    }
}
