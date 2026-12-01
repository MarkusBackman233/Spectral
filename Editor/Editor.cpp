#ifdef EDITOR
#include "pch.cpp"

#include "Editor.h"
#include "Effect.h"
#include "src/IMGUI/imgui.h"

#include "src/IMGUI/imgui_internal.h"
#include "GameObject.h"
#include "Matrix.h"
#include "ObjectManager.h"
#include "iRender.h"
#include "src/IMGUI/imgui_impl_dx11.h"
#include "src/IMGUI/imgui_impl_win32.h"
#include "RenderManager.h"
#include <ppltasks.h>
#include "IOManager.h"
#include "StringUtils.h"
#include "EditorUtils.h"
#include "MeshComponent.h"
#include "LightComponent.h"
#include "Light.h"
#include "TerrainComponent.h"
#include "Logger.h"
#include "SceneManager.h"
#include "TimeManager.h"
#include "Intersection.h"
#include "PropertyWindowFactory.h"
#include "Mesh.h"
#include "ComponentFactory.h"
#include "ScriptComponent.h"
#include "UndoTransform.h"
#include "filesystem"
#include "iInput.h"
#include "InputManager.h"
#include "GuiManager.h"
#include "Vector4.h"
#include "MathFunctions.h"
#include "ColorGrading.h"
#include "ResourceManager.h"
#include "UndoCreateGameObject.h"
#include "UndoSetParent.h"
#include "UndoGroup.h"
#include "UndoUnpackPrefab.h"
#include "UndoRename.h"
#include "UndoComponent.h"
#include "UndoSceneSettings.h"
#include "GpuProfiler.h"
#include "UndoModelMaterials.h"
#include "UndoConvertToPrefab.h"
#include "UndoAssetOperation.h"
#include "UndoDeleteGameObject.h"
#include "ReflectionProbeComponent.h"
#include "ReflectionProbePlacement.h"
#include "TerrainEditor.h"
#include "MaterialEditor.h"
#include "Prefab.h"
#include "Model.h"
#include "Texture.h"
#include "AudioSource.h"
#include "DefaultMaterial.h"
#include "Thumbnail.h"
#include "BrushComponent.h"
#include <fstream>
#include <sstream>
#include <ctime>
#include <functional>
#include "../Engine/RenderManager.h"
#include "../Engine/PbrRender.h"
#include "../Engine/ArmIKComponent.h"
#include "../Engine/PhysicsVisualizer.h"
#include "../Engine/Model.h"
#include "../Engine/NavigationManager.h"

using namespace Spectral;

int Editor::ColorPickerMask = ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoPicker | ImGuiColorEditFlags_NoOptions | ImGuiColorEditFlags_NoSmallPreview | ImGuiColorEditFlags_NoTooltip 
| ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoDragDrop 
| ImGuiColorEditFlags_NoBorder | ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_Uint8;

struct PlayLightingSnapshot
{
    Scene::LightingSettings Settings;
};

Editor::Editor()
    : m_currentGizmoOperation(ImGuizmo::TRANSLATE)
    , m_currentGizmoMode(ImGuizmo::WORLD)
    , m_useSnap(false)
    , m_started(false)
    , m_isViewportHovered(false)
    , m_windowsOpen(true)
    , m_rightMenuSizeX(400)
    , m_leftMenuSizeX(200)
    , m_defaultImageSize{100,100}
    , m_propertyWindow(nullptr)
{
    //ImGuizmo::AllowAxisFlip(false);
    m_defaultWindowFlags = ImGuiWindowFlags_None;


    Logger::Info("Welcome!");
}

Editor::~Editor()
{
}

void Editor::Shutdown()
{
    m_prefabEditor.Shutdown();
    m_propertyWindow = nullptr;
    m_playSnapshot.clear();
    m_playKept.clear();
    m_pendingEdits.clear();
    m_undoStack.clear();
    m_editUndoStack.clear();
}


void Editor::PreRender()
{

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    m_script.Step();
    ImGui::NewFrame();
    m_script.LateStep();
    ImGuizmo::BeginFrame();
}

void Editor::Render()
{
    ImGui::Render();
    // Timed without holding the context lock while ImGui draws
    ID3D11DeviceContext* uiContext = nullptr;
    {
        LockedContext lockedContext = Render::GetContext();
        uiContext = lockedContext.GetContext();
        GpuProfiler::Get().Begin(uiContext, "Editor UI");
    }
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    {
        LockedContext lockedContext = Render::GetContext();
        GpuProfiler::Get().End(uiContext, "Editor UI");
    }
    if (!m_screenshotPath.empty())
    {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        RenderManager::GetInstance()->GetDeviceResources()->GetBackBufferTarget()->GetResource(resource.GetAddressOf());
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (SUCCEEDED(resource.As(&texture)) && EditorUtils::SaveTextureToBitmap(texture.Get(), m_screenshotPath))
        {
            Logger::Info("Screenshot saved to {}", m_screenshotPath.string());
        }
    }

    // Editor windows with an OS window of their own (the prefab editor). What RenderPlatformWindowsDefault does, with
    // the screenshot of each window taken before it is presented
    if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        ImGui::UpdatePlatformWindows();
        ImGuiPlatformIO& platformIO = ImGui::GetPlatformIO();
        for (int i = 1; i < platformIO.Viewports.Size; i++)
        {
            ImGuiViewport* viewport = platformIO.Viewports[i];
            if (viewport->Flags & ImGuiViewportFlags_IsMinimized)
            {
                if (!m_screenshotPath.empty())
                {
                    Logger::Warning("OS window {} is minimized, no screenshot", i);
                }
                continue;
            }
            if (platformIO.Platform_RenderWindow) platformIO.Platform_RenderWindow(viewport, nullptr);
            if (platformIO.Renderer_RenderWindow) platformIO.Renderer_RenderWindow(viewport, nullptr);
            // The DX11 backend's viewport data starts with the window's swap chain (ImGui_ImplDX11_ViewportData)
            if (!m_screenshotPath.empty() && viewport->RendererUserData)
            {
                IDXGISwapChain* swapChain = *static_cast<IDXGISwapChain**>(viewport->RendererUserData);
                Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
                std::filesystem::path path = m_screenshotPath;
                path.replace_filename(m_screenshotPath.stem().string() + "_window" + std::to_string(i) + m_screenshotPath.extension().string());
                if (swapChain && SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(texture.GetAddressOf()))) && EditorUtils::SaveTextureToBitmap(texture.Get(), path))
                {
                    Logger::Info("Screenshot saved to {}", path.string());
                }
                else
                {
                    Logger::Warning("Could not save the screenshot of OS window {}", i);
                }
            }
            if (platformIO.Platform_SwapBuffers) platformIO.Platform_SwapBuffers(viewport, nullptr);
            if (platformIO.Renderer_SwapBuffers) platformIO.Renderer_SwapBuffers(viewport, nullptr);
        }
    }
    m_screenshotPath.clear();
}

void Editor::UpdatePlayEditSelfTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-playedittest") != IOManager::LaunchArguments.end();
    if (!enabled)
    {
        return;
    }
    static int frame = 0;
    static int failures = 0;
    static unsigned long long sunId = 0;
    static std::string sunState;
    static size_t sunComponents = 0;
    static unsigned long long instanceId = 0;
    static size_t instanceComponents = 0;
    static size_t undoSize = 0;
    static std::string keptSunState;
    static unsigned long long groundId = 0;
    static std::string prefabBackup;
    static size_t prefabComponents = 0;
    frame++;
    auto check = [](bool condition, const std::string& description)
    {
        if (condition) Logger::Info("PLAYEDITTEST PASS: {}", description);
        else { failures++; Logger::Error("PLAYEDITTEST FAIL: {}", description); }
    };
    auto find = [](unsigned long long id) -> GameObject*
    {
        for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
        {
            if (gameObject->GetId() == id) return gameObject.get();
        }
        return nullptr;
    };

    if (frame == 30)
    {
        GameObject* sun = ObjectManager::GetMainInstance()->FindGameObject("Sun");
        check(sun && sun->GetComponentOfType<LightComponent>(), "the scene has a sun light");
        if (!sun) return;
        sunId = sun->GetId();
        sunState = UndoComponent::SaveState(sun->GetComponentOfType<LightComponent>().get());
        sunComponents = sun->GetComponents().size();
        // a prefab instance to change while playing, its parts are read only in edit mode
        auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>("Guard.prefab");
        GameObject* instance = PrefabEditor::Instantiate(prefab, Math::Vector3(3.0f, 0.0f, 3.0f));
        instanceId = instance ? instance->GetId() : 0;
        instanceComponents = instance ? instance->GetComponents().size() : 0;
        check(instance && IsPrefabLocked(instance), "a prefab instance is read only in edit mode");
        undoSize = GetUndoStackSize();
        m_gameFullscreen = true;
        StartSimulation();
    }
    else if (frame == 40)
    {
        check(IsStarted() && IsGameFullscreen(), "the game plays fullscreen");
        const ImGuiWindow* window = ImGui::FindWindowByName("###PrefabEditor");
        check(!window || !window->WasActive, "no second OS window opens when the game starts");
        check(GetUndoStackSize() == 0, "edits while playing have their own undo stack");
        GameObject* sun = find(sunId);
        GameObject* instance = find(instanceId);
        check(instance && !IsPrefabLocked(instance), "prefab instances can be changed while playing");
        if (sun && instance)
        {
            // what the inspector does: a value, a name, an added and a removed component
            sun->GetComponentOfType<LightComponent>()->GetLight()->Attenuation += 5.0f;
            MarkPlayEdit(sun);
            sun->SetName("PlayEditRenamedSun");
            auto added = ComponentFactory::CreateComponent(sun, Component::Type::AudioSource);
            sun->AddComponent(added);
            if (!instance->GetComponents().empty())
            {
                auto removed = instance->GetComponents().back();
                AddUndoAction(UndoComponent::Removed(instance, removed));
                instance->RemoveComponent(removed);
                MarkPlayEdit(instance);
            }
            // what a script's SetParent does: the sun under the instance, the ground under a spawned object that is
            // then destroyed
            sun->SetParent(instance);
            GameObject* ground = ObjectManager::GetMainInstance()->FindGameObject("Ground");
            groundId = ground ? ground->GetId() : 0;
            if (ground)
            {
                GameObject* spawned = ObjectManager::GetMainInstance()->CreateObject("PlayEditSpawned", true);
                ground->SetParent(spawned);
                ObjectManager::GetMainInstance()->QueueDestroy(spawned);
                ObjectManager::GetMainInstance()->ProcessDestroyQueue();
                check(find(groundId) != nullptr && !find(groundId)->IsActive(), "a scene object attached to a destroyed spawned object is hidden, not destroyed");
            }
        }
        StopSimulation();
    }
    else if (frame == 44)
    {
        check(!IsStarted(), "the game stopped");
        GameObject* sun = find(sunId);
        GameObject* instance = find(instanceId);
        check(sun && sun->GetName() == "Sun", "the name changed while playing is back");
        check(sun && sun->GetComponents().size() == sunComponents, "the component added while playing is gone");
        check(sun && sun->GetComponentOfType<LightComponent>() && UndoComponent::SaveState(sun->GetComponentOfType<LightComponent>().get()) == sunState,
            "the light's value changed while playing is back");
        check(instance && instance->GetComponents().size() == instanceComponents, "the component removed while playing is back");
        const std::vector<GameObject*> instanceChildren = instance ? instance->GetChildren() : std::vector<GameObject*>();
        check(sun && sun->GetParent() == nullptr && std::find(instanceChildren.begin(), instanceChildren.end(), sun) == instanceChildren.end(),
            "a scene object reparented while playing is back under its parent");
        GameObject* ground = find(groundId);
        check(ground && ground->GetParent() == nullptr && ground->IsActive(), "the scene object attached to the spawned object is back");
        check(GetUndoStackSize() == undoSize, "the edit mode's undo stack is back");

        // windowed: the game plays in the viewport panel
        m_gameFullscreen = false;
        StartSimulation();
    }
    else if (frame == 52)
    {
        check(IsStarted() && !IsGameFullscreen(), "the game plays in the viewport panel");
        const ImGuiWindow* viewport = ImGui::FindWindowByName("Viewport");
        check(viewport && viewport->WasActive, "the viewport panel is shown while playing windowed");
        // The panel's image area, the render targets are made for it
        const Math::Vector2 size = RenderManager::GetInstance()->GetViewportSize();
        const ImVec2 panel = viewport ? ImVec2(viewport->ContentRegionRect.GetWidth(), viewport->ContentRegionRect.GetHeight()) : ImVec2(0.0f, 0.0f);
        check(viewport && std::abs(size.x - panel.x) < 2.0f && std::abs(size.y - panel.y) < 2.0f,
            "the game renders at the viewport panel's size (" + std::to_string(size.x) + "x" + std::to_string(size.y) + ", panel " +
            std::to_string(panel.x) + "x" + std::to_string(panel.y) + ")");
        const ImGuiWindow* tools = ImGui::FindWindowByName("###PrefabEditor");
        check(!tools || !tools->WasActive, "no running scene tab while the editor's own panels show the scene");
        StopSimulation();
        m_gameFullscreen = true;
    }
    else if (frame == 56)
    {
        check(GetUndoStackSize() == undoSize, "the edit mode's undo stack is back after windowed play");
        m_gameFullscreen = true;
        StartSimulation();
    }
    else if (frame == 62)
    {
        const ImGuiWindow* window = ImGui::FindWindowByName("###PrefabEditor");
        check(!window || !window->WasActive, "the running scene's window stays closed until it is asked for");
        // Shift+F1
        m_prefabEditor.ShowPlayingScene(true);
    }
    else if (frame == 66)
    {
        const ImGuiWindow* window = ImGui::FindWindowByName("###PrefabEditor");
        check(window && window->WasActive, "Shift+F1 opens the running scene in the second window");
        GameObject* sun = find(sunId);
        GameObject* instance = find(instanceId);
        auto prefab = instance ? instance->GetPrefab() : nullptr;
        check(sun && instance && prefab, "the sun and the prefab instance are there");
        if (sun && instance && prefab)
        {
            auto light = sun->GetComponentOfType<LightComponent>();
            light->GetLight()->Attenuation += 3.0f;
            MarkPlayEdit(sun);
            check(GetPlayEditState(sun) == PlayEditState::Changed, "a changed object is undone unless kept");
            KeepPlayEdits(sun);
            check(GetPlayEditState(sun) == PlayEditState::Kept, "Keep Changes keeps the object");
            light->GetLight()->Attenuation += 1.0f;
            check(GetPlayEditState(sun) == PlayEditState::Changed, "a change after keeping isn't kept until kept again");
            KeepPlayEdits(sun);
            keptSunState = UndoComponent::SaveState(light.get());

            // Apply to Prefab: the prefab file is put back afterwards
            std::ifstream file(PrefabEditor::GetPrefabPath(prefab), std::ios::binary);
            prefabBackup.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
            prefabComponents = prefab->GetPrefabRoot()->GetComponents().size();
            instance->AddComponent(ComponentFactory::CreateComponent(instance, Component::Type::AudioSource));
            MarkPlayEdit(instance);
            KeepPlayEdits(instance);
            check(GetPlayEditState(instance) == PlayEditState::Kept, "Apply to Prefab keeps the instance");
        }
        StopSimulation();
    }
    else if (frame == 70)
    {
        GameObject* sun = find(sunId);
        auto light = sun ? sun->GetComponentOfType<LightComponent>() : nullptr;
        check(light && UndoComponent::SaveState(light.get()) == keptSunState, "the kept value stays after the game stops");
        check(GetUndoStackSize() == undoSize + 1, "keeping is one edit mode undo step");
        GameObject* instance = find(instanceId);
        auto prefab = instance ? instance->GetPrefab() : nullptr;
        check(prefab && prefab->GetPrefabRoot()->GetComponents().size() == prefabComponents + 1, "the component added while playing was applied to the prefab");
        check(instance && instance->GetComponents().size() == instanceComponents + 1, "the instance was rebuilt from the changed prefab");
        std::ifstream file(prefab ? PrefabEditor::GetPrefabPath(prefab) : std::filesystem::path(), std::ios::binary);
        const std::string written((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        file.close();
        check(!written.empty() && written != prefabBackup, "the prefab file was written");

        UndoLast();
        light = sun ? sun->GetComponentOfType<LightComponent>() : nullptr;
        check(light && UndoComponent::SaveState(light.get()) == sunState, "undo puts the kept value back");

        if (prefab && !prefabBackup.empty())
        {
            const auto path = PrefabEditor::GetPrefabPath(prefab);
            std::ofstream(path, std::ios::binary | std::ios::trunc) << prefabBackup;
            prefab->Reload(path);
            std::vector<GameObject*> instances;
            for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
            {
                if (gameObject->GetPrefab() == prefab)
                {
                    instances.push_back(gameObject.get());
                }
            }
            for (GameObject* other : instances)
            {
                PrefabEditor::RebuildInstance(other, prefab);
            }
            check(prefab->GetPrefabRoot()->GetComponents().size() == prefabComponents, "the prefab file was put back");
        }

        // clean up the instance
        if (GameObject* instance = find(instanceId))
        {
            ObjectManager::GetMainInstance()->Destroy(instance);
        }
        m_objectSelector.SetSelectedGameObject(nullptr);
        Logger::Info(failures == 0 ? "PLAYEDITTEST RESULT: ALL PASSED" : "PLAYEDITTEST RESULT: FAILED");
        PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
    }
}

void Editor::UpdateScriptPropertySelfTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-scriptpropertytest") != IOManager::LaunchArguments.end();
    static int frame = 0;
    if (!enabled || ++frame != 30)
    {
        return;
    }
    int failures = 0;
    auto check = [&failures](bool condition, const std::string& description)
    {
        if (condition) Logger::Info("SCRIPTPROPERTYTEST PASS: {}", description);
        else { failures++; Logger::Error("SCRIPTPROPERTYTEST FAIL: {}", description); }
    };

    // A script outside the project, found through the resource's path
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "SpectralScriptPropertyTest.lua";
    {
        std::ofstream stream(file);
        stream <<
            "local before = 1\n"
            "local P = Properties {\n"
            "    Damage = 25,\n"
            "    Automatic = true,\n"
            "    Label = \"Rifle\",\n"
            "    Offset = Vector3(1, 2, 3),\n"
            "    FireSounds = List(\"audio\", { \"a.wav\", \"b.wav\" }),\n"
            "    Reload = Asset(\"animation\", \"Reload\"),\n"
            "    Spread = List{ 0.5, 1.0 },\n"
            "    Extra = { nested = { 1 } },\n"
            "}\n"
            "This:GetName() -- needs the game, never reached when the editor reads the properties\n"
            "function OnMessage(name)\n"
            "    if name == 'damage' then return P.Damage end\n"
            "    if name == 'sounds' then return #P.FireSounds end\n"
            "    if name == 'firstsound' then return P.FireSounds[1] == 'c.wav' and 1 or 0 end\n"
            "    if name == 'spread' then return P.Spread[2] end\n"
            "    if name == 'offset' then return P.Offset.y end\n"
            "    if name == 'reload' then return P.Reload == 'Reload' and 1 or 0 end\n"
            "    if name == 'extra' then return P.Extra.nested[1] end\n"
            "    return -1\n"
            "end\n";
    }

    std::string error;
    const auto declared = Script::ReadDeclaredProperties(file, error);
    check(error.empty(), "the declaration is read without running the rest of the file (" + error + ")");
    std::string order;
    for (const auto& property : declared)
    {
        order += property.Name + " ";
    }
    check(order == "Damage Automatic Label Offset FireSounds Reload Spread ", "properties are listed in file order, tables of tables are left out (" + order + ")");
    const auto findDeclared = [&](const std::string& name) -> const ScriptProperty*
    {
        for (const auto& property : declared) if (property.Name == name) return &property;
        return nullptr;
    };
    const ScriptProperty* sounds = findDeclared("FireSounds");
    check(sounds && sounds->IsList && sounds->Type == ScriptProperty::Kind::Asset && sounds->AssetType == ResourceType::Audio && sounds->Values.size() == 2,
        "List(\"audio\", ...) is a list of sound files with its defaults");
    const ScriptProperty* spread = findDeclared("Spread");
    check(spread && spread->IsList && spread->Type == ScriptProperty::Kind::Number, "List{ numbers } infers a number list");
    const ScriptProperty* offset = findDeclared("Offset");
    check(offset && offset->Type == ScriptProperty::Kind::Vector3 && offset->Values.front().Vector.y == 2.0f, "Vector3 values are properties");

    // Values changed on the object go through the component's saved json
    ScriptProperty damage = *findDeclared("Damage");
    damage.Values.front().Number = 40.0;
    ScriptProperty changedSounds = *sounds;
    changedSounds.Values.resize(1);
    changedSounds.Values.front().String = "c.wav";
    Json::Object saved;
    Json::Object properties;
    properties.emplace(damage.Name, damage.Save());
    properties.emplace(changedSounds.Name, changedSounds.Save());
    saved.emplace("Properties", properties);
    rapidjson::Document document;
    document.Parse(Json(saved).ToString().c_str());

    GameObject* object = ObjectManager::GetInstance()->CreateObject("ScriptPropertyTest");
    auto component = std::static_pointer_cast<ScriptComponent>(ComponentFactory::CreateComponent(object, Component::Type::Script));
    object->AddComponent(component);
    component->LoadComponent(document);
    auto resource = std::make_shared<Script>();
    resource->m_filename = file.filename().string();
    resource->SetPath(file);
    component->SetScript(resource);
    component->Start();

    auto script = component->GetScript();
    const auto message = [&](const char* name) { return script->OnMessage(name, 0.0, nullptr); };
    check(message("damage") == 40.0, "the running script gets the object's number");
    check(message("sounds") == 1.0 && message("firstsound") == 1.0, "the running script gets the object's sound list");
    check(message("spread") == 1.0 && message("offset") == 2.0 && message("reload") == 1.0, "unchanged properties keep the script's defaults");
    check(message("extra") == 1.0, "values that aren't properties are passed through");

    damage.Values.front().Number = 7.0;
    script->SetLiveProperty(damage);
    changedSounds.Values.resize(3);
    script->SetLiveProperty(changedSounds);
    check(message("damage") == 7.0 && message("sounds") == 3.0, "inspector edits reach the running script");

    rapidjson::Document roundTrip;
    roundTrip.Parse(Json(component->SaveComponent()).ToString().c_str());
    auto copy = std::static_pointer_cast<ScriptComponent>(ComponentFactory::CreateComponent(object, Component::Type::Script));
    copy->LoadComponent(roundTrip);
    const auto& overrides = copy->GetPropertyOverrides();
    check(overrides.size() == 2, "the changed values are saved and loaded");
    for (const auto& property : overrides)
    {
        const ScriptProperty& expected = property.Name == "Damage" ? damage : changedSounds;
        check(property.SameType(expected) && (property.Name == "Damage" ? property.Values.front().Number == 40.0 : property.Values.size() == 1),
            "saved " + property.Name + " keeps its kind and values");
    }

    // What undo does while playing: the loaded component takes over the running script and its values
    copy->TakeOverRunningScript(*component);
    check(copy->GetScript() == script && message("damage") == 40.0 && message("sounds") == 1.0, "undo while playing keeps the script running with the restored values");

    ObjectManager::GetInstance()->Destroy(object);
    std::filesystem::remove(file);
    Logger::Info(failures == 0 ? "SCRIPTPROPERTYTEST RESULT: ALL PASSED" : "SCRIPTPROPERTYTEST RESULT: FAILED");
    PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
}

void Editor::UpdateArmIKSelfTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-armiktest") != IOManager::LaunchArguments.end();
    static int frame = 0;
    if (!enabled || ++frame != 5)
    {
        return;
    }

    int failures = 0;
    const auto check = [&failures](bool condition, const char* name)
    {
        if (condition)
        {
            Logger::Info("ARMIKTEST PASS: {}", name);
        }
        else
        {
            failures++;
            Logger::Error("ARMIKTEST FAIL: {}", name);
        }
    };
    const auto isNear = [](const Math::Vector3& a, const Math::Vector3& b, float tolerance = 1e-3f) { return (a - b).Length() < tolerance; };

    // Root, shoulder, elbow, hand, finger. The arm is straight along x (T pose)
    Skeleton skeleton;
    const auto addNode = [&skeleton](const char* name, int32_t parent, const Math::Vector3& position)
    {
        SkeletonNode node;
        node.Name = name;
        node.Parent = parent;
        node.LocalBind = Math::Matrix::MakeTranslation(position);
        skeleton.Nodes.push_back(node);
    };
    addNode("Root", -1, Math::Vector3(0.0f, 0.0f, 0.0f));
    addNode("Shoulder", 0, Math::Vector3(0.2f, 1.5f, 0.0f));
    addNode("Elbow", 1, Math::Vector3(0.3f, 0.0f, 0.0f));
    addNode("Hand", 2, Math::Vector3(0.25f, 0.0f, 0.0f));
    addNode("Finger", 3, Math::Vector3(0.05f, 0.0f, 0.0f));
    const auto bindLocals = [&skeleton]()
    {
        std::vector<Math::Matrix> local;
        for (const auto& node : skeleton.Nodes)
        {
            local.push_back(node.LocalBind);
        }
        return local;
    };
    const auto modelOf = [&skeleton](const std::vector<Math::Matrix>& local)
    {
        std::vector<Math::Matrix> model(local.size());
        for (size_t i = 0; i < local.size(); i++)
        {
            model[i] = skeleton.Nodes[i].Parent >= 0 ? local[i] * model[skeleton.Nodes[i].Parent] : local[i];
        }
        return model;
    };
    const auto lengthsKept = [](const std::vector<Math::Matrix>& model)
    {
        return std::abs((model[2].GetPosition() - model[1].GetPosition()).Length() - 0.3f) < 1e-3f &&
            std::abs((model[3].GetPosition() - model[2].GetPosition()).Length() - 0.25f) < 1e-3f &&
            std::abs((model[4].GetPosition() - model[3].GetPosition()).Length() - 0.05f) < 1e-3f;
    };
    // Where the elbow is, away from the shoulder to hand line
    const auto elbowSide = [](const std::vector<Math::Matrix>& model)
    {
        const Math::Vector3 a = model[1].GetPosition();
        const Math::Vector3 line = (model[3].GetPosition() - a).GetNormal();
        const Math::Vector3 elbow = model[2].GetPosition() - a;
        return elbow - line * elbow.Dot(line);
    };

    const Math::Vector3 reachable(0.45f, 1.25f, 0.25f);
    {
        auto local = bindLocals();
        const bool solved = ArmIKComponent::SolveTwoBone(skeleton, local, 1, 2, 3, Math::Matrix::MakeTranslation(reachable), 1.0f, false, nullptr);
        const auto model = modelOf(local);
        check(solved && isNear(model[3].GetPosition(), reachable), "a straight arm reaches a target in range");
        check(lengthsKept(model), "the bones keep their lengths");
        check(isNear(model[1].GetPosition(), Math::Vector3(0.2f, 1.5f, 0.0f)), "the shoulder stays where it is");
    }
    {
        auto local = bindLocals();
        const Math::Vector3 farTarget(3.0f, 1.5f, 1.0f);
        ArmIKComponent::SolveTwoBone(skeleton, local, 1, 2, 3, Math::Matrix::MakeTranslation(farTarget), 1.0f, false, nullptr);
        const auto model = modelOf(local);
        const Math::Vector3 shoulder(0.2f, 1.5f, 0.0f);
        const Math::Vector3 expected = shoulder + (farTarget - shoulder).GetNormal() * 0.55f;
        check(isNear(model[3].GetPosition(), expected, 2e-3f) && lengthsKept(model), "out of reach the arm points straight at the target");
    }

    // Animated pose with the elbow bent: the forearm turned around z
    auto bent = bindLocals();
    bent[2] = Math::Matrix::MakeRotationAA(Math::Vector3(0.0f, 0.0f, 1.0f), 1.2f) * bent[2];
    const Math::Vector3 bentSide = elbowSide(modelOf(bent));
    {
        auto local = bent;
        ArmIKComponent::SolveTwoBone(skeleton, local, 1, 2, 3, Math::Matrix::MakeTranslation(reachable), 1.0f, false, nullptr);
        const auto model = modelOf(local);
        check(isNear(model[3].GetPosition(), reachable) && lengthsKept(model), "a bent arm reaches the target");
        check(elbowSide(model).Dot(bentSide) > 0.0f, "the elbow stays on the side the animation bends it to");
    }
    {
        auto local = bent;
        const Math::Vector3 pole(0.3f, 1.5f, -1.0f);
        ArmIKComponent::SolveTwoBone(skeleton, local, 1, 2, 3, Math::Matrix::MakeTranslation(reachable), 1.0f, false, &pole);
        const auto model = modelOf(local);
        const Math::Vector3 a = model[1].GetPosition();
        const Math::Vector3 line = (reachable - a).GetNormal();
        const Math::Vector3 poleSide = (pole - a) - line * (pole - a).Dot(line);
        check(isNear(model[3].GetPosition(), reachable) && elbowSide(model).GetNormal().Dot(poleSide.GetNormal()) > 0.99f, "the elbow bends toward the pole");
    }
    {
        auto local = bent;
        const Math::Matrix target = Math::Matrix::MakeRotationAA(Math::Vector3(0.0f, 1.0f, 0.0f), 0.7f) * Math::Matrix::MakeRotationAA(Math::Vector3(1.0f, 0.0f, 0.0f), 0.4f) * Math::Matrix::MakeTranslation(reachable);
        ArmIKComponent::SolveTwoBone(skeleton, local, 1, 2, 3, target, 1.0f, true, nullptr);
        const auto model = modelOf(local);
        bool rowsMatch = true;
        for (int row = 0; row < 3; row++)
        {
            const Math::Vector3 handRow(model[3].data[row][0], model[3].data[row][1], model[3].data[row][2]);
            const Math::Vector3 targetRow(target.data[row][0], target.data[row][1], target.data[row][2]);
            rowsMatch &= isNear(handRow, targetRow);
        }
        check(rowsMatch && isNear(model[3].GetPosition(), reachable), "Match Rotation turns the hand like the target");
        check(lengthsKept(model), "the finger follows the turned hand");
    }
    {
        auto local = bent;
        const Math::Vector3 animatedHand = modelOf(bent)[3].GetPosition();
        ArmIKComponent::SolveTwoBone(skeleton, local, 1, 2, 3, Math::Matrix::MakeTranslation(reachable), 0.5f, false, nullptr);
        check(isNear(modelOf(local)[3].GetPosition(), (animatedHand + reachable) * 0.5f), "weight 0.5 goes half way from the animated hand");
        auto unchanged = bent;
        check(!ArmIKComponent::SolveTwoBone(skeleton, unchanged, 1, 2, 3, Math::Matrix::MakeTranslation(reachable), 0.0f, false, nullptr) &&
            isNear(modelOf(unchanged)[3].GetPosition(), animatedHand), "weight 0 leaves the animation alone");
        auto wrongOrder = bent;
        check(!ArmIKComponent::SolveTwoBone(skeleton, wrongOrder, 2, 1, 3, Math::Matrix::MakeTranslation(reachable), 1.0f, false, nullptr), "a chain in the wrong order is refused");
    }

    // Auto setup by names: the Huge soldier's rig (twist bones) and Mixamo
    {
        Model model;
        Skeleton& rig = model.m_skeleton;
        const auto add = [&rig](const char* name, int32_t parent)
        {
            SkeletonNode node;
            node.Name = name;
            node.Parent = parent;
            rig.Nodes.push_back(node);
            return static_cast<int32_t>(rig.Nodes.size() - 1);
        };
        const int32_t spine = add("Spine3", -1);
        int32_t node = add("LArmCollarbone", spine);
        node = add("LArmUpper1", node);
        node = add("LArmUpper2", node);
        node = add("LArmForearm1", node);
        node = add("LArmForearm2", node);
        node = add("LArmHand", node);
        add("LArmIndex1", node);
        node = add("mixamorig:RightShoulder", spine);
        node = add("mixamorig:RightArm", node);
        node = add("mixamorig:RightForeArm", node);
        node = add("mixamorig:RightHand", node);
        add("mixamorig:RightHandIndex1", node);
        const auto arms = ArmIKComponent::AutoSetup(model);
        check(arms.size() == 2, "auto setup finds both arms");
        check(arms.size() == 2 && arms[0].Name == "Left" && arms[0].UpperBone == "LArmUpper1" && arms[0].LowerBone == "LArmForearm1" && arms[0].HandBone == "LArmHand",
            "the left arm takes the top bone of each twist chain");
        check(arms.size() == 2 && arms[1].Name == "Right" && arms[1].UpperBone == "mixamorig:RightArm" && arms[1].LowerBone == "mixamorig:RightForeArm" && arms[1].HandBone == "mixamorig:RightHand",
            "Mixamo names are found");
    }

    Logger::Info(failures == 0 ? "ARMIKTEST RESULT: ALL PASSED" : "ARMIKTEST RESULT: FAILED");
    PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
}

void Editor::UpdateLuaUtilSelfTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-luautiltest") != IOManager::LaunchArguments.end();
    static int frame = 0;
    if (!enabled || ++frame != 30)
    {
        return;
    }

    const std::filesystem::path file = std::filesystem::temp_directory_path() / "SpectralLuaUtilTest.lua";
    {
        std::ofstream stream(file);
        stream << R"LUA(
local failures = 0
local reachedEnd = false
local function check(condition, name)
    if condition then Log("LUAUTILTEST PASS: " .. name)
    else failures = failures + 1 LogError("LUAUTILTEST FAIL: " .. name) end
end
local function near(a, b) return math.abs(a - b) < 1e-4 end
local function vnear(a, b) return (a - b):Length() < 1e-3 end

function Start()
    check(Mathf.Lerp(0, 10, 0.25) == 2.5 and Mathf.Lerp(0, 10, 2) == 10, "Lerp clamps t")
    check(vnear(Mathf.Lerp(Vector3(0, 0, 0), Vector3(2, 4, 6), 0.5), Vector3(1, 2, 3)), "Lerp works with Vector3")
    check(near(Mathf.InverseLerp(10, 20, 15), 0.5) and near(Mathf.Remap(5, 0, 10, 100, 200), 150), "InverseLerp and Remap")
    check(Mathf.Clamp(5, 0, 3) == 3 and Mathf.Round(1.256, 2) == 1.26 and Mathf.Snap(7, 5) == 5, "Clamp, Round, Snap")
    check(Mathf.MoveTowards(0, 10, 3) == 3 and Mathf.MoveTowards(9, 10, 3) == 10, "MoveTowards with numbers")
    check(vnear(Mathf.MoveTowards(Vector3(), Vector3(10, 0, 0), 4), Vector3(4, 0, 0)), "MoveTowards with vectors")
    check(near(Mathf.DeltaAngle(math.rad(350), math.rad(10)), math.rad(20)), "DeltaAngle takes the short way")
    check(near(Mathf.PingPong(3, 2), 1) and near(Mathf.Repeat(-1, 3), 2), "PingPong and Repeat")
    check(near(Mathf.Damp(0, 10, 1000, 1), 10) and Mathf.Damp(0, 10, 5, 0.01) < 1, "Damp")

    local x, v = 0, 0
    for i = 1, 300 do x, v = Mathf.SmoothDamp(x, 10, v, 0.2, 1 / 60) end
    check(near(x, 10), "SmoothDamp reaches the target")
    local p, pv = Vector3(), nil
    for i = 1, 300 do p, pv = Mathf.SmoothDamp(p, Vector3(5, 0, 5), pv, 0.2, 1 / 60) end
    check(vnear(p, Vector3(5, 0, 5)), "SmoothDamp with vectors")

    local yaw = 0.7
    local front = MakeTransform(Vector3(), Vector3(0, yaw, 0)):GetFront()
    check(vnear(Mathf.YawToDirection(yaw), front), "YawToDirection matches MakeTransform")
    check(near(Mathf.DirectionToYaw(front), yaw), "DirectionToYaw inverts it")
    check(vnear(Mathf.RotateY(Mathf.YawToDirection(0.2), 0.5), Mathf.YawToDirection(0.7)), "RotateY turns like yaw")
    check(near(Mathf.Angle(Vector3(1, 0, 0), Vector3(0, 0, 1)), math.pi / 2), "Angle")
    check(vnear(Mathf.Reflect(Vector3(1, -1, 0), Vector3(0, 1, 0)), Vector3(1, 1, 0)), "Reflect")
    check(vnear(Mathf.ClampMagnitude(Vector3(10, 0, 0), 2), Vector3(2, 0, 0)), "ClampMagnitude")

    check(near(Mathf.Ease.OutCubic(0), 0) and near(Mathf.Ease.OutCubic(1), 1) and near(Mathf.Ease.OutBounce(1), 1)
        and near(Mathf.Ease.OutElastic(1), 1) and near(Mathf.Ease.InOutQuad(0.5), 0.5), "easing starts at 0 and ends at 1")
    local inRange = true
    for i = 1, 500 do
        local n = Mathf.RandomInt(1, 3)
        local f = Mathf.RandomRange(2, 4)
        if n < 1 or n > 3 or f < 2 or f > 4 then inRange = false end
    end
    check(inRange, "random values stay in range")
    check(Mathf.RandomWeighted({ 0, 1, 0 }) == 2 and Mathf.RandomElement({ 7 }) == 7, "RandomWeighted and RandomElement")
    check(near(Mathf.RandomOnUnitSphere():Length(), 1) and Mathf.RandomInsideCircle(2):Length() <= 2, "random directions")

    local timer = Util.Timer(1, true)
    local fired = 0
    for i = 1, 25 do if timer:Update(0.1) then fired = fired + 1 end end
    check(fired == 2, "a looping timer fires every second")
    local once = Util.Timer(0.5)
    local onceFired = 0
    for i = 1, 20 do if once:Update(0.1) then onceFired = onceFired + 1 end end
    check(onceFired == 1 and once:Progress() == 1, "a one shot timer fires once")
    local cooldown = Util.Cooldown(0.5)
    check(cooldown:Trigger() and not cooldown:Trigger(), "a cooldown blocks until it recovers")
    cooldown:Update(0.6)
    check(cooldown:Ready(), "a cooldown recovers")
    check(Util.FormatTime(75) == "1:15" and Util.FormatTime(3725) == "1:02:05", "FormatTime")
    local copy = Util.DeepCopy({ a = { b = Vector3(1, 2, 3) }, o = This })
    check(copy.a.b.y == 2 and copy.o == This, "DeepCopy copies vectors and keeps engine objects")
    check(Util.Count({ a = 1, b = 2, 3 }) == 3 and Util.IndexOf({ 5, 6, 7 }, 6) == 2 and Util.Contains({ 1, 2 }, 2), "Count, IndexOf, Contains")
    local list = { 1, 2, 3, 4 }
    check(#Util.Filter(list, function(n) return n % 2 == 0 end) == 2 and Util.Map(list, function(n) return n * 2 end)[4] == 8, "Map and Filter")
    check(Util.MinBy({ 5, 2, 8 }, function(n) return n end) == 2, "MinBy")
    check(type(Util.Dump({ 1, { x = 2 } })) == "string", "Dump")

    local a = CreateObject("ParentTestA")
    local b = CreateObject("ParentTestB")
    a:SetPosition(Vector3(5, 0, 0))
    b:SetPosition(Vector3(1, 2, 3))
    check(b:SetParent(a) and b:GetParent() == a and #a:GetChildren() == 1, "SetParent")
    check(vnear(b:GetPosition(), Vector3(1, 2, 3)), "SetParent keeps the world position")
    a:SetPosition(Vector3(6, 0, 0))
    check(vnear(b:GetPosition(), Vector3(2, 2, 3)), "a child moves with its parent")
    check(not a:SetParent(b) and a:GetParent() == nil, "an object can't be parented to its own child")
    b:Unparent()
    check(b:GetParent() == nil and #a:GetChildren() == 0 and vnear(b:GetPosition(), Vector3(2, 2, 3)), "Unparent keeps the world position")
    b:SetPosition(Vector3(0, 1, 0))
    b:SetParent(a, false)
    check(b:GetParent() == a and vnear(b:GetPosition(), Vector3(6, 1, 0)), "SetParent(parent, false) keeps the local transform")
    b:SetParent(nil)
    check(b:GetParent() == nil, "SetParent(nil) unparents")

    local c = CreateObject("ParentTestC")
    b:SetParent(a)
    c:SetParent(b)
    check(a:FindChildRecursive("ParentTestC") == c and a:FindChild("ParentTestC") == nil, "FindChildRecursive finds a grandchild")
    check(a:FindChildRecursive("ParentTestB") == b and a:FindChildRecursive("Nothing") == nil, "FindChildRecursive")
    c:Unparent()
    b:Unparent()

    local target = GetGameObjectWithName("MessageTarget")
    check(target ~= nil, "the message target exists")
    if target then
        local t = SendMessage(target, "table")
        check(type(t) == "table" and t[1] == 1 and t[2] == "two" and t[3] == true, "SendMessage returns a table")
        check(type(t) == "table" and vnear(t.pos, Vector3(1, 2, 3)) and t.nested.owner == target and t.nested.sender == This and t.self == t,
            "a returned table keeps its vectors, objects and cycles")
        check(SendMessage(target, "string") == "hello" and SendMessage(target, "false") == false, "SendMessage returns strings and booleans")
        check(vnear(SendMessage(target, "vector", Vector3(1, 0, 0)), Vector3(2, 0, 0)), "SendMessage sends and returns a Vector3")
        check(SendMessage(target, "object") == target, "SendMessage returns a GameObject")
        check(SendMessage(target, "number") == 10, "number answers of several scripts add up")
        check(SendMessage(target, "unknown") == 0 and SendMessage(target, "function") == 0, "no answer or a function gives 0")

        local sent = { x = 1, list = { 1, 2 }, who = This }
        local echoed = SendMessage(target, "echo", sent)
        check(type(echoed) == "table" and echoed ~= sent and echoed.x == 1 and echoed.list[2] == 2 and echoed.who == This, "SendMessage sends a table")
        check(SendMessage(target, "echo", "hi") == "hi" and SendMessage(target, "echo", This) == This and SendMessage(target, "echo", false) == false,
            "SendMessage sends strings, objects and booleans")
        check(SendMessage(target, "echo", 3) == 6, "a sent number still works (two scripts add up)")
        check(SendMessage(target, "echo") == 0, "nothing sent arrives as 0")
        check(SendMessage(target, "sender") == This, "OnMessage's third argument is the sender")
        SendMessage(target, "mutate", sent)
        check(sent.x == 1, "the receiver gets a copy of a sent table")
    end
    reachedEnd = true
end

function OnMessage(name)
    if name == "random" then return math.random() end
    -- a Lua error stops Start before the end, that is a failure too
    return failures + (reachedEnd and 0 or 1)
end
)LUA";
    }

    // Two scripts answering messages, for SendMessage's return values
    const std::filesystem::path responderFile = std::filesystem::temp_directory_path() / "SpectralMessageTest.lua";
    {
        std::ofstream stream(responderFile);
        stream << R"LUA(
function OnMessage(name, value, sender)
    if name == "table" then
        local t = { 1, "two", true, pos = Vector3(1, 2, 3), nested = { sender = sender, owner = This } }
        t.self = t
        return t
    elseif name == "string" then return "hello"
    elseif name == "false" then return false
    elseif name == "vector" then return value + value
    elseif name == "object" then return This
    elseif name == "number" then return 5
    elseif name == "function" then return function() end
    elseif name == "echo" then return value
    elseif name == "sender" then return sender
    elseif name == "mutate" then value.x = 99 return 0
    end
end
)LUA";
    }
    GameObject* messageTarget = ObjectManager::GetInstance()->CreateObject("MessageTarget");
    for (int i = 0; i < 2; i++)
    {
        auto responder = std::make_shared<Script>();
        responder->m_filename = responderFile.filename().string();
        responder->SetPath(responderFile);
        auto component = std::make_shared<ScriptComponent>(messageTarget);
        component->SetScript(responder);
        messageTarget->AddComponent(component);
        component->Start();
    }

    GameObject* object = ObjectManager::GetInstance()->CreateObject("LuaUtilTest");
    const auto run = [&]()
    {
        auto script = std::make_shared<Script>();
        script->m_filename = file.filename().string();
        script->SetPath(file);
        script->Start(object);
        return script;
    };
    auto first = run();
    auto second = run();
    const double failures = first->OnMessage("failures", 0.0, nullptr);
    const bool differentRandom = first->OnMessage("random", 0.0, nullptr) != second->OnMessage("random", 0.0, nullptr);
    if (differentRandom) Logger::Info("LUAUTILTEST PASS: every script gets its own random sequence");
    else Logger::Error("LUAUTILTEST FAIL: every script gets its own random sequence");

    ObjectManager::GetInstance()->Destroy(object);
    ObjectManager::GetInstance()->Destroy(messageTarget);
    std::filesystem::remove(responderFile);
    for (const char* name : { "ParentTestA", "ParentTestB", "ParentTestC" })
    {
        // Both runs of the script made them
        while (GameObject* created = ObjectManager::GetInstance()->FindGameObject(name))
        {
            ObjectManager::GetInstance()->Destroy(created);
        }
    }
    std::filesystem::remove(file);
    Logger::Info(failures == 0.0 && differentRandom ? "LUAUTILTEST RESULT: ALL PASSED" : "LUAUTILTEST RESULT: FAILED");
    PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
}

void Editor::UpdateHierarchySelfTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-hierarchytest") != IOManager::LaunchArguments.end();
    if (!enabled)
    {
        return;
    }
    static int frame = 0;
    static int failures = 0;
    static std::map<std::string, GameObject*> objects;
    frame++;
    auto check = [](bool condition, const std::string& description)
    {
        if (condition) Logger::Info("HIERARCHYTEST PASS: {}", description);
        else { failures++; Logger::Error("HIERARCHYTEST FAIL: {}", description); }
    };
    // A click with the modifier keys held, only for this call
    auto click = [this](GameObject* object, bool control, bool shift)
    {
        ImGuiIO& io = ImGui::GetIO();
        const bool oldControl = io.KeyCtrl, oldShift = io.KeyShift;
        io.KeyCtrl = control;
        io.KeyShift = shift;
        HierarchyClick(object);
        io.KeyCtrl = oldControl;
        io.KeyShift = oldShift;
    };
    auto selected = [this]() { return m_objectSelector.GetSelectedGameObjects(); };
    auto rowIndex = [this](GameObject* object) { return std::find(m_hierarchyRowsLast.begin(), m_hierarchyRowsLast.end(), object) - m_hierarchyRowsLast.begin(); };

    if (frame > 2)
    {
        ImGui::SetWindowPos("Game Objects", ImVec2(30.0f, 70.0f));
        ImGui::SetWindowSize("Game Objects", ImVec2(380.0f, 560.0f));
        ImGui::SetWindowFocus("Game Objects");
    }
    if (frame == 30)
    {
        auto create = [](const std::string& name, Component::Type type)
        {
            GameObject* object = ObjectManager::GetInstance()->CreateObject(name);
            if (type != Component::Type::Invalid)
            {
                auto component = ComponentFactory::CreateComponent(object, type);
                if (type == Component::Type::Mesh)
                {
                    std::static_pointer_cast<MeshComponent>(component)->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
                }
                object->AddComponent(component);
            }
            return object;
        };
        objects["A"] = create("HTest Crate", Component::Type::Mesh);
        objects["B"] = create("HTest Building", Component::Type::Invalid);
        objects["Child"] = create("HTest Wall", Component::Type::Brush);
        objects["Child"]->SetParent(objects["B"]);
        objects["C"] = create("HTest Lamp", Component::Type::Light);
        objects["C"]->AddComponent(ComponentFactory::CreateComponent(objects["C"], Component::Type::Script));
        objects["D"] = create("HTest Barrel", Component::Type::Mesh);
        objects["D"]->AddComponent(ComponentFactory::CreateComponent(objects["D"], Component::Type::AudioSource));
    }
    else if (frame == 33)
    {
        GameObject* a = objects["A"];
        GameObject* b = objects["B"];
        GameObject* c = objects["C"];
        GameObject* d = objects["D"];
        check(rowIndex(a) < rowIndex(b) && rowIndex(b) < rowIndex(c) && rowIndex(c) < rowIndex(d) && rowIndex(d) < static_cast<long long>(m_hierarchyRowsLast.size()), "rows are in creation order");

        click(a, false, false);
        check(selected().size() == 1 && selected()[0] == a, "click selects one object");
        click(d, false, true);
        check(selected().size() == 4 && selected().back() == d, "Shift+click selects the range, the clicked object is active");
        click(b, true, false);
        check(selected().size() == 3 && !m_objectSelector.IsGameObjectSelected(b), "Ctrl+click removes an object");
        click(b, true, false);
        check(selected().size() == 4 && selected().back() == b, "Ctrl+click adds it back as the active object");
        click(c, false, false);
        check(selected().size() == 4 && m_hierarchyPendingClick == c, "a click inside a multi selection waits for the release, so it can be dragged");
        m_hierarchyPendingClick = nullptr;

        // Children of a selected object move with it, they are not selected separately
        m_objectSelector.SetSelectedGameObject(b);
        m_objectSelector.AddToSelection(objects["Child"]);
        check(selected().size() == 1, "a child of a selected object is not added");

        // Dragging the selection onto an object parents all of it, one undo puts it back
        m_objectSelector.SetSelectedGameObject(a);
        m_objectSelector.AddToSelection(d);
        const size_t undoBefore = GetUndoStackSize();
        ReparentSelection(c);
        check(a->GetParent() == c && d->GetParent() == c, "drop parents every selected object");
        check(GetUndoStackSize() == undoBefore + 1, "reparenting is one undo action");
        UndoLast();
        check(a->GetParent() == nullptr && d->GetParent() == nullptr, "undo moves them back");
        m_objectSelector.SetSelectedGameObject(b);
        ReparentSelection(objects["Child"]);
        check(b->GetParent() == nullptr, "an object can not be dropped below itself");

        ImGuiTextFilter filter("Wall");
        check(HierarchyMatches(b, filter) && !HierarchyMatches(a, filter), "search shows the parents of matches");

        m_objectSelector.SetSelectedGameObject(c);
        m_objectSelector.DuplicateSelected(this);
        GameObject* copy = m_objectSelector.SelectedGameObject();
        check(copy && copy != c && copy->GetName() == c->GetName() && copy->GetCreationIndex() > d->GetCreationIndex(), "duplicate is selected and goes to the end of the list");
        objects["Copy"] = copy;

        // A selection to look at, made outside the hierarchy (like a viewport click) so the list scrolls to it
        m_objectSelector.SetSelectedGameObject(a);
        m_objectSelector.AddToSelection(d);
        m_objectSelector.AddToSelection(objects["Copy"]);
        m_objectSelector.AddToSelection(objects["Child"]); // active, it is inside the closed Building
    }
    else if (frame == 36)
    {
        check(m_hierarchyReveal == nullptr && objects["B"] && std::find(m_hierarchyRowsLast.begin(), m_hierarchyRowsLast.end(), objects["Child"]) != m_hierarchyRowsLast.end(),
            "an object selected outside the list opens its parents in the list");

        // Groups: Ctrl+G puts the selection into a new group that keeps their places and takes new objects
        GameObject* a = objects["A"];
        GameObject* d = objects["D"];
        a->SetPosition(Math::Vector3(3.0f, 1.0f, -2.0f));
        m_objectSelector.SetSelectedGameObject(a);
        m_objectSelector.AddToSelection(d);
        const size_t undoBefore = GetUndoStackSize();
        GameObject* group = CreateGroup(nullptr, true);
        objects["Group"] = group;
        check(group && group->IsGroup() && a->GetParent() == group && d->GetParent() == group, "Group Selected puts the selection in a new group");
        check((a->GetWorldMatrix().GetPosition() - Math::Vector3(3.0f, 1.0f, -2.0f)).Length() < 1e-4f, "objects keep their place in a group");
        check(GetUndoStackSize() == undoBefore + 1 && GetCurrentGroup() == group && m_objectSelector.SelectedGameObject() == group, "one undo step, the group is selected and current");
        GameObject* added = ObjectManager::GetInstance()->CreateObject("HTest Added");
        PlaceInCurrentGroup(added);
        check(added->GetParent() == group, "new objects go into the current group");
        group->SetName("HTest Village");

        // Switching the group off switches everything in it off, the objects keep their own switch
        SetEnabledWithUndo({ group }, false);
        check(!group->IsEnabled() && !a->IsActive() && a->IsEnabled() && !a->IsEnabledInHierarchy() && !added->IsActive(), "a disabled group turns its objects off");
        check(ObjectManager::GetInstance()->FindGameObject("HTest Village") == group, "a disabled group is found by name");
        UndoLast();
        check(group->IsEnabled() && a->IsActive(), "undo enables the group again");
        a->SetEnabled(false);
        added->SetParent(nullptr);
        check(added->IsActive(), "taken out of a group an object follows its new parent");
        added->SetParent(group);
        SetEnabledWithUndo({ group }, false);
        group->SetEnabled(true);
        check(!a->IsActive() && d->IsActive(), "an object switched off itself stays off in an enabled group");
        a->SetEnabled(true);

        // Duplicates keep both flags
        group->SetEnabled(false);
        m_objectSelector.SetSelectedGameObject(group);
        m_objectSelector.DuplicateSelected(this);
        GameObject* groupCopy = m_objectSelector.SelectedGameObject();
        check(groupCopy && groupCopy != group && groupCopy->IsGroup() && !groupCopy->IsEnabled() && groupCopy->GetChildren().size() == 3, "a duplicated group is a disabled group with copies of its objects");
        UndoLast();
        group->SetEnabled(true);
        const Json::Object saved = IOManager::SaveGameObject(group);
        group->SetEnabled(false);
        const Json::Object savedOff = IOManager::SaveGameObject(group);
        group->SetEnabled(true);
        check(saved.count("Group") == 1 && saved.count("Enabled") == 0 && savedOff.count("Enabled") == 1, "Group is saved, Enabled only when off");

        // Deleting an object of a group and undoing puts it back into the group
        const unsigned long long dId = d->GetId();
        m_objectSelector.SetSelectedGameObject(d);
        m_objectSelector.DeleteSelected(this);
        UndoLast();
        GameObject* restored = nullptr;
        for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
        {
            if (object->GetId() == dId) restored = object.get();
        }
        check(restored && restored->GetParent() == group, "undo of a delete puts the object back in its group");
        objects["D"] = restored;

        // Ungroup moves the objects up, undo brings the group back around them without copies
        const unsigned long long groupId = group->GetId();
        Ungroup(group);
        check(a->GetParent() == nullptr && !ObjectManager::GetInstance()->IsAlive(group), "Ungroup moves the objects up and deletes the group");
        UndoLast();
        GameObject* back = nullptr;
        int crates = 0;
        for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
        {
            if (object->GetId() == groupId) back = object.get();
            if (object->GetName() == "HTest Crate") crates++;
        }
        check(back && back->IsGroup() && a->GetParent() == back && crates == 1, "undo of Ungroup restores the group around its objects, without copies");
        objects["Group"] = back;
        if (back)
        {
            back->SetEnabled(false); // greyed in the screenshot
            m_hierarchyReveal = a;
        }
        SetCurrentGroup(back);
        m_objectSelector.SetSelectedGameObject(nullptr);
    }
    else if (frame == 38)
    {
        m_screenshotPath = IOManager::ExecutableDirectory / "hierarchy_test.bmp";
    }
    else if (frame == 40)
    {
        for (const auto& [key, object] : objects)
        {
            if (object && ObjectManager::GetInstance()->IsAlive(object) && object->GetParent() == nullptr) ObjectManager::GetInstance()->Destroy(object);
        }
        m_objectSelector.SetSelectedGameObject(nullptr);
        Logger::Info(failures == 0 ? "HIERARCHYTEST RESULT: ALL PASSED" : "HIERARCHYTEST RESULT: FAILED");
        PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
    }
}
void Editor::Update(float deltaTime)
{
    // The scene's viewport is the last thing that drew a gizmo last frame. The prefab editor draws its own before the
    // scene picks, and asking ImGuizmo then answered for that one: clicks on the scene's gizmo selected what was behind it
    m_sceneGizmoOver = ImGuizmo::IsOver();

    m_mainViewport = ImGui::GetMainViewport(); 
    // Opened outside the ImGui frame since it destroys every scene object
    if (!m_pendingScene.empty())
    {
        const std::filesystem::path scenePath = m_pendingScene;
        m_pendingScene.clear();
        OpenScene(scenePath);
    }
    if (m_pendingNewScene)
    {
        m_pendingNewScene = false;
        NewScene();
    }
    // The scene was reset by the game state at the start of this frame, the edits made while playing go now
    if (m_playRevertPending)
    {
        m_playRevertPending = false;
        RevertPlayEdits();
    }
    // A built game: the game's GUI and nothing of the editor
    if (m_gameMode)
    {
        PreRender();
        RenderManager::GetInstance()->GetGuiManager()->Render();
        InputManager::GetInstance()->SetEnabled(true);
        return;
    }
    if (m_windowTitleScene != IOManager::CurrentSceneName)
    {
        m_windowTitleScene = IOManager::CurrentSceneName;
        Render::SetWindowTitle("Spectral | " + IOManager::ProjectName + " | " + m_windowTitleScene);
    }
    PreRender();


    TopMenu();
    m_gameBuilder.Update();
    // In the level builder's focus mode its panels go around the viewport and the dock space is the area between
    // them. The same id keeps the saved layout, the hidden panels give their space to the viewport
    // (DockSpaceOverViewport with a smaller area: the same host window name and dock space id)
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    ImVec2 dockPosition = mainViewport->WorkPos;
    ImVec2 dockSize = mainViewport->WorkSize;
    if (!m_started && !m_terrainEditor && m_levelBuilder.IsFocusMode())
    {
        m_levelBuilder.GetFocusViewportArea(dockPosition, dockSize);
    }
    ImGui::SetNextWindowPos(dockPosition);
    ImGui::SetNextWindowSize(dockSize);
    ImGui::SetNextWindowViewport(mainViewport->ID);
    char dockHostName[32];
    ImFormatString(dockHostName, IM_ARRAYSIZE(dockHostName), "WindowOverViewport_%08X", mainViewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin(dockHostName, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar(3);
    ImGui::DockSpace(ImGui::GetID("DockSpace"), ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::End();


    // The game's GUI covers the main window, unless the game plays in the viewport panel (drawn there, Viewport)
    if (!m_started || m_gameFullscreen)
    {
        RenderManager::GetInstance()->GetGuiManager()->Render();
    }
    // View > Profiler (F3), in every mode: a panel, or an overlay while the game plays fullscreen
    m_profilerWindow.Update(m_started && m_gameFullscreen);

    // Keys go to the scene unless the prefab editor's window has them (from the last frame)
    m_hasKeyboardFocus = !m_prefabEditor.HasFocus();

    // Text fields have their own Ctrl+Z
    if (!m_started && m_hasKeyboardFocus && !ImGui::GetIO().WantTextInput && Input::GetKeyHeld(InputId::Control) && Input::GetKeyPressed(InputId::Z))
    {
        UndoLast();
    }
    if (!m_started && !ImGui::GetIO().WantTextInput && Input::GetKeyHeld(InputId::Control) && Input::GetKeyPressed(InputId::B))
    {
        SetLevelBuilderActive(!m_levelBuilder.IsActive());
    }
    // Physics shapes, also while playing (ImGui's keys reach the editor in both windows)
    if (!ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_P, false))
    {
        PhysicsVisualizer::GetSettings().Enabled = !PhysicsVisualizer::GetSettings().Enabled;
    }
    if (!m_started && m_hasKeyboardFocus && !ImGui::GetIO().WantTextInput && Input::GetKeyHeld(InputId::Control) && Input::GetKeyPressed(InputId::S))
    {
        SaveScene();
    }
    if (!m_started && m_hasKeyboardFocus && !ImGui::GetIO().WantTextInput && !Input::GetKeyHeld(InputId::Control) && !Input::GetKeyHeld(InputId::Mouse2) &&
        m_isViewportHovered && !m_levelBuilder.IsActive() && Input::GetKeyPressed(InputId::F))
    {
        FocusSelection();
    }

    UpdateTerrainSelfTest();
    UpdateVegetationSelfTest();
    UpdateVehicleSelfTest(deltaTime);
    UpdateGrabSelfTest(deltaTime);
    UpdateRopeSelfTest(deltaTime);
    UpdateRopeDriveTest(deltaTime);
    UpdateTreeCutSelfTest(deltaTime);
    UpdateStressTest();
    if (m_terrainEditor)
    {
        bool stayOpen = m_terrainEditor->Update();

        if (!stayOpen)
        {
            m_terrainEditor.reset();
            m_terrainEditor = nullptr;
            m_undoFloor = m_undoFloorBeforeTerrainEditor;
        };
        m_editorCameraController.Update(deltaTime, true);
        m_assetBrowser.Update();

        Viewport(false);
        CommitPendingEdits();
        return;
    }


    //ImGui::SetNextWindowSize(ImVec2(500,500));
    //if (ImGui::Begin("Viewport"))
    //{
    //
    //    ID3D11ShaderResourceView* srv = RenderManager::GetInstance()->GetDeviceResources()->RenderTargetSRV();
    //    ImVec2 imageSize = ImGui::GetContentRegionAvail();
    //    ImGui::Image((void*)srv, imageSize);
    //    ImGui::End();
    //}
    //

    bool open = true;


    // Its own OS window with the prefab tabs (and the running scene's while the game is fullscreen). Before the
    // scene's viewport, so the scene's gizmo is the last one drawn when the next frame starts (m_sceneGizmoOver)
    m_prefabEditor.Update(deltaTime);
    UpdatePlayEditSelfTest();
    UpdateScriptPropertySelfTest();
    UpdateLuaUtilSelfTest();
    UpdateArmIKSelfTest();

    if (!m_started)
    {
        // The level builder does its own picking
        const bool levelBuilder = m_levelBuilder.IsActive();
        if (levelBuilder)
        {
            m_levelBuilder.Update();
        }
        else
        {
            m_objectSelector.HandleRaycastSelection();
            DrawGrid();
        }
        if (m_showImGuiDemo)
        {
            ImGui::ShowDemoWindow(&m_showImGuiDemo);
        }
        DrawComponentGizmos();
        for (auto* selectedGameObject : m_objectSelector.GetSelectedGameObjects())
        {
            DrawObjectOutline(selectedGameObject, false);
        }

        // The level builder's focus mode shows only its panel and the viewport, docked panels that aren't drawn
        // give their space to the viewport
        if (!m_levelBuilder.IsFocusMode())
        {
            m_assetBrowser.Update();
            PropertiesWindow();
            GameObjectsWindow();
            AssetSelectionEdit();
        }
        Viewport(!levelBuilder || m_levelBuilder.UsesObjectGizmo());
        m_prefabEditor.UpdateSelfTest();
        m_levelBuilder.UpdateSelfTest();
        m_levelBuilder.UpdateGISelfTest();
        UpdateHierarchySelfTest();

    }
    else if (!m_gameFullscreen)
    {
        // The game plays in the viewport panel, the scene's panels stay usable around it
        m_assetBrowser.Update();
        PropertiesWindow();
        GameObjectsWindow();
        AssetSelectionEdit();
        Viewport(false);
        // Drawn in the viewport panel, or dropped when it isn't shown
        RenderManager::GetInstance()->GetGuiManager()->ClearCommands();
        // Shift+F1 gives the mouse and keys back to the editor, a click in the game takes them again
        if (m_gameViewFocused && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_F1, false))
        {
            ImGui::SetWindowFocus(nullptr);
            m_gameViewFocused = false;
        }
    }
    else if (!ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_F1, false))
    {
        // Fullscreen: Shift+F1 opens the running scene's hierarchy and inspector in the second window (and closes it)
        m_prefabEditor.ShowPlayingScene(!m_prefabEditor.IsShowingPlayingScene());
    }
    // The game only hears the keyboard and mouse that are meant for it
    InputManager::GetInstance()->SetEnabled(!m_started || m_gameFullscreen || m_gameViewFocused);
    m_editorCameraController.Update(deltaTime, !m_started);

    /*
    if (ImGui::Begin("Profiling"))
    {
        bool pauseCollection = ProfilerManager::GetInstance()->IsCollectionPaused();
        ImGui::Checkbox("Pause Profiling", &pauseCollection);
        ProfilerManager::GetInstance()->SetCollectionPaused(pauseCollection);
        for (const auto& [timerName, time] : ProfilerManager::GetInstance()->GetTimers())
        {
            ImGui::Text(std::string("Timer: " + timerName).c_str());
            std::vector<float> timerValues(time.size());
            for (size_t i = 0; i < time.size(); i++)
            {
                timerValues[i] = static_cast<float>(time[i]);
            }

            ImGui::PlotLines("##plot", &timerValues.front(), static_cast<int>(timerValues.size()), 0, "", 0.0f, 80.0f);
            ImGui::SameLine();

            ImGui::Text(std::to_string(time.front()).c_str());

            ImGui::Separator();
        }
        ImGui::End();
    }
    */
    if (m_propertyWindow)
    {
        m_propertyWindow->Update();
    }
    ModelImportWindow();
    CommitPendingEdits();
    // Last, it draws what was added to the prefab editor's world and view this frame
    if (!m_terrainEditor)
    {
        m_prefabEditor.RenderView();
    }
}

void Editor::HandleDropFile(const std::vector<std::filesystem::path>& filenames, bool askModelSettings)
{
    for (auto& filename : filenames)
    {
        // Editor scripts can't click the window, and a model's textures are imported without asking
        if (askModelSettings && !m_script.IsRunning() && IOManager::IsModelFile(filename))
        {
            m_pendingModelImports.push_back(filename);
            continue;
        }
        if (IOManager::IsModelFile(filename))
        {
            ImportModelFile(filename);
            continue;
        }
        IOManager::LoadDroppedResource(filename);
    }
    GetAssetBrowser()->RefreshFolder();
    //std::vector<Concurrency::task<void>> tasks;
    //
    //for (const auto& filename : filenames)
    //{
    //    Logger::Info("Loading drop file: " + filename.filename().string());
    //
    //    tasks.push_back(
    //        Concurrency::create_task(
    //            [filename]()
    //    {
    //        IOManager::LoadDroppedResource(filename);
    //    }
    //        )
    //    );
    //}
    //
    //Concurrency::when_all(tasks.begin(), tasks.end()).then([this]()
    //{
    //    GetAssetBrowser()->RefreshFolder();
    //});
}

void Editor::ImportModelFile(const std::filesystem::path& file)
{
    IOManager::ModelImportSettings settings;
    settings.SplitMeshes = m_importSplit;
    settings.Material = m_importMaterial;
    IOManager::LoadDroppedResource(file, settings);
}

void Editor::ModelImportWindow()
{
    if (m_pendingModelImports.empty())
    {
        return;
    }
    const std::filesystem::path file = m_pendingModelImports.front();
    if (m_importInfoFile != file)
    {
        m_importInfoFile = file;
        const IOManager::ModelFileInfo info = IOManager::InspectModelFile(file);
        m_importInfoValid = info.Valid;
        m_importInfoAnimated = info.Animated;
        m_importInfoMeshes = info.Meshes;
        m_importInfoObjects = info.Objects;
        m_importInfoMaterials = info.Materials;
    }

    const char* title = "Import Model";
    if (!ImGui::IsPopupOpen(title))
    {
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(460.0f, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings))
    {
        return;
    }

    enum class Choice { None, Import, ImportAll, Skip, Cancel } choice = Choice::None;

    ImGui::TextUnformatted(file.filename().string().c_str());
    if (m_pendingModelImports.size() > 1)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("(%d more after this)", static_cast<int>(m_pendingModelImports.size() - 1));
    }
    if (m_importInfoValid)
    {
        ImGui::TextDisabled("%u meshes in %u objects, %u materials%s", m_importInfoMeshes, m_importInfoObjects, m_importInfoMaterials,
            m_importInfoAnimated ? ", skinned / animated" : "");
    }
    else
    {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "The file could not be read");
    }
    ImGui::TextDisabled("Saved in %s", GetAssetBrowser()->m_currentOpenFolder.filename().string().c_str());

    ImGui::SeparatorText("Meshes");
    int mode = m_importSplit ? 1 : 0;
    ImGui::BeginDisabled(m_importInfoAnimated);
    ImGui::RadioButton("One model", &mode, 0);
    ImGui::SetItemTooltip("Every mesh in the file goes into one .model, placed as one object");
    ImGui::RadioButton("Separate models", &mode, 1);
    ImGui::SetItemTooltip("A .model per object in the file (<file>_<object>.model), each placed as a child object\n"
        "at its position in the file, under one parent object named after the file.\n"
        "Objects that use the same meshes share one model.");
    ImGui::EndDisabled();
    if (!m_importInfoAnimated)
    {
        m_importSplit = mode == 1;
    }
    else
    {
        ImGui::TextDisabled("Skinned and animated files are always one model (one skeleton)");
    }

    ImGui::SeparatorText("Material");
    bool useMaterial = m_importMaterial != nullptr;
    if (ImGui::Checkbox("Use one material for all meshes", &useMaterial))
    {
        if (!useMaterial)
        {
            m_importMaterial = nullptr;
        }
        else
        {
            m_importMaterial = ResourceManager::GetInstance()->GetResource<DefaultMaterial>("Default.material");
        }
    }
    ImGui::SetItemTooltip("Off = the file's materials become .material files (with their textures)");
    if (useMaterial)
    {
        const std::string preview = m_importMaterial ? m_importMaterial->GetFilename() : "(none)";
        if (ImGui::BeginCombo("Material", preview.c_str(), ImGuiComboFlags_HeightLarge))
        {
            auto materials = ResourceManager::GetInstance()->GetResources<DefaultMaterial>();
            materials.erase(std::remove(materials.begin(), materials.end(), nullptr), materials.end());
            std::sort(materials.begin(), materials.end(), [](const auto& a, const auto& b) { return a->GetFilename() < b->GetFilename(); });
            for (const auto& material : materials)
            {
                if (ImGui::Selectable(material->GetFilename().c_str(), material == m_importMaterial))
                {
                    m_importMaterial = material;
                }
            }
            ImGui::EndCombo();
        }
        std::shared_ptr<DefaultMaterial> dropped;
        if (GetDropResource(dropped))
        {
            m_importMaterial = dropped;
        }
        ImGui::SetItemTooltip("Pick one, or drag a material from the asset browser here");
    }

    ImGui::Separator();
    ImGui::BeginDisabled(!m_importInfoValid);
    if (ImGui::Button("Import", ImVec2(100.0f, 0.0f)))
    {
        choice = Choice::Import;
    }
    ImGui::EndDisabled();
    if (m_pendingModelImports.size() > 1)
    {
        ImGui::SameLine();
        if (ImGui::Button("Import All"))
        {
            choice = Choice::ImportAll;
        }
        ImGui::SetItemTooltip("Imports this and the other dropped models with these settings");
        ImGui::SameLine();
        if (ImGui::Button("Skip"))
        {
            choice = Choice::Skip;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        choice = Choice::Cancel;
    }

    if (choice != Choice::None)
    {
        std::vector<std::filesystem::path> toImport;
        if (choice == Choice::Import)
        {
            toImport.push_back(file);
            m_pendingModelImports.pop_front();
        }
        else if (choice == Choice::ImportAll)
        {
            toImport.assign(m_pendingModelImports.begin(), m_pendingModelImports.end());
            m_pendingModelImports.clear();
        }
        else if (choice == Choice::Skip)
        {
            m_pendingModelImports.pop_front();
        }
        else
        {
            m_pendingModelImports.clear();
        }
        for (const auto& path : toImport)
        {
            ImportModelFile(path);
        }
        if (!toImport.empty())
        {
            GetAssetBrowser()->RefreshFolder();
        }
        m_importInfoFile.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Icon in front of an object's name: its most telling component, cubes for prefabs, a folder for empty parents
static void GetHierarchyIcon(GameObject* gameObject, const Component*& primary, const char*& glyph, ImU32& color)
{
    static const Component::Type priority[] = {
        Component::Type::Camera, Component::Type::Light, Component::Type::Vehicle, Component::Type::CharacterController, Component::Type::Terrain,
        Component::Type::Brush, Component::Type::Mesh, Component::Type::Particle, Component::Type::AudioSource,
        Component::Type::Vegetation, Component::Type::NavmeshActor, Component::Type::Animator, Component::Type::Script,
        Component::Type::Rigidbody, Component::Type::PhysicsShape, Component::Type::Joint, Component::Type::ReflectionProbe, Component::Type::GIVolume, Component::Type::NavMeshBounds,
    };
    primary = nullptr;
    if (gameObject->IsPrefab())
    {
        glyph = "\xef\x86\xb3"; // ICON_FA_CUBES
        color = IM_COL32(115, 190, 255, 255);
        return;
    }
    for (Component::Type type : priority)
    {
        for (const auto& component : gameObject->GetComponents())
        {
            if (component->GetComponentType() == type && component->GetIconGlyph())
            {
                primary = component.get();
                glyph = component->GetIconGlyph();
                color = component->GetIconColor();
                return;
            }
        }
    }
    glyph = gameObject->GetChildren().empty() ? "\xef\x86\x92" : "\xef\x81\xbb"; // ICON_FA_CIRCLE_DOT : ICON_FA_FOLDER
    color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
}

bool Editor::IsStructureLocked() const
{
    // The game's reset can't bring back objects deleted, created or moved in the hierarchy while it plays
    return m_started && !m_editingPrefab;
}

const char* Editor::HierarchyPayload() const
{
    // Rows of the scene and of the prefab editor can't be dropped on each other, they are different worlds
    return m_editingPrefab ? "_PREFAB_GAMEOBJECT" : "_GAMEOBJECT";
}

bool Editor::HierarchyMatches(GameObject* gameObject, const ImGuiTextFilter& filter)
{
    if (filter.PassFilter(gameObject->GetName().c_str()))
    {
        return true;
    }
    for (GameObject* child : gameObject->GetChildren())
    {
        if (HierarchyMatches(child, filter))
        {
            return true;
        }
    }
    return false;
}

void Editor::HierarchyClick(GameObject* gameObject)
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyShift && m_hierarchyAnchor && ObjectManager::GetInstance()->IsAlive(m_hierarchyAnchor))
    {
        auto anchor = std::find(m_hierarchyRowsLast.begin(), m_hierarchyRowsLast.end(), m_hierarchyAnchor);
        auto clicked = std::find(m_hierarchyRowsLast.begin(), m_hierarchyRowsLast.end(), gameObject);
        if (anchor != m_hierarchyRowsLast.end() && clicked != m_hierarchyRowsLast.end())
        {
            // Every visible row between the last clicked one and this one, Ctrl+Shift adds the range to the selection
            if (!io.KeyCtrl)
            {
                m_objectSelector.SetSelectedGameObject(nullptr);
            }
            auto first = std::min(anchor, clicked);
            auto last = std::max(anchor, clicked);
            for (auto it = first; it <= last; ++it)
            {
                if (*it != gameObject)
                {
                    m_objectSelector.AddToSelection(*it);
                }
            }
            m_objectSelector.AddToSelection(gameObject); // the clicked one is the active object
            return;
        }
    }
    m_hierarchyAnchor = gameObject;
    if (io.KeyCtrl)
    {
        m_objectSelector.ToggleSelected(gameObject);
        return;
    }
    if (m_objectSelector.IsGameObjectSelected(gameObject) && m_objectSelector.GetSelectedGameObjects().size() > 1)
    {
        m_hierarchyPendingClick = gameObject;
        return;
    }
    m_objectSelector.SetSelectedGameObject(gameObject);
}

void Editor::ReparentSelection(GameObject* newParent)
{
    if (newParent && IsPrefabLocked(newParent))
    {
        return;
    }
    std::vector<std::shared_ptr<Undo>> actions;
    const std::vector<GameObject*> selected = m_objectSelector.GetSelectedGameObjects();
    for (GameObject* object : selected)
    {
        // Parts of prefab instances stay where they are, and an object can not go below itself
        if (IsTransformLocked(object) || object == newParent || object->GetParent() == newParent ||
            (newParent && newParent->HasGameObjectInParentHierarchy(object)))
        {
            continue;
        }
        actions.push_back(std::make_shared<UndoSetParent>(object, object->GetParent()));
        object->SetParent(newParent);
    }
    if (!actions.empty())
    {
        AddUndoAction(actions.size() == 1 ? actions.front() : std::make_shared<UndoGroup>(std::move(actions)));
    }
}

GameObject* Editor::GetCurrentGroup()
{
    // Only the scene has one, the prefab editor puts new objects into the prefab
    if (m_currentGroupId == 0 || m_editingPrefab)
    {
        return nullptr;
    }
    for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
    {
        if (gameObject->GetId() == m_currentGroupId)
        {
            return gameObject->IsRemoved() ? nullptr : gameObject.get();
        }
    }
    // Deleted
    m_currentGroupId = 0;
    return nullptr;
}

void Editor::SetCurrentGroup(GameObject* group)
{
    m_currentGroupId = group && !m_editingPrefab ? group->GetId() : 0;
}

void Editor::PlaceInCurrentGroup(GameObject* object)
{
    GameObject* group = GetCurrentGroup();
    if (!group || !object || object == group || object->GetParent() != nullptr || IsStructureLocked() ||
        ObjectManager::GetInstance() != ObjectManager::GetMainInstance())
    {
        return;
    }
    object->SetParent(group);
}

GameObject* Editor::CreateGroup(GameObject* parent, bool fromSelection)
{
    std::vector<GameObject*> members;
    if (fromSelection)
    {
        for (GameObject* object : m_objectSelector.GetSelectedGameObjects())
        {
            // Parts of prefab instances stay in their instance. A selected object whose parent is selected too
            // moves with its parent
            bool parentSelected = false;
            for (GameObject* other : m_objectSelector.GetSelectedGameObjects())
            {
                parentSelected |= other != object && object->HasGameObjectInParentHierarchy(other);
            }
            if (!IsTransformLocked(object) && !parentSelected)
            {
                members.push_back(object);
            }
        }
        if (members.empty())
        {
            return nullptr;
        }
        // Where the selection is: under their parent when they share one
        parent = members.front()->GetParent();
        for (GameObject* member : members)
        {
            if (member->GetParent() != parent)
            {
                parent = nullptr;
                break;
            }
        }
    }
    if (parent && IsPrefabLocked(parent))
    {
        parent = nullptr;
    }

    std::vector<std::shared_ptr<Undo>> actions;
    GameObject* group = ObjectManager::GetInstance()->CreateObject("New Group");
    group->SetGroup(true);
    actions.push_back(std::make_shared<UndoCreateGameObject>(group));
    if (parent)
    {
        // A folder: no transform of its own, its children keep theirs
        group->SetParent(parent);
        group->SetLocalMatrix(Math::Matrix::MakeIdentity());
    }
    for (GameObject* member : members)
    {
        actions.push_back(std::make_shared<UndoSetParent>(member, member->GetParent()));
        member->SetParent(group);
    }
    AddUndoAction(actions.size() == 1 ? actions.front() : std::make_shared<UndoGroup>(std::move(actions)));
    m_objectSelector.SetSelectedGameObject(group);
    m_hierarchyReveal = group;
    SetCurrentGroup(group);
    return group;
}

void Editor::Ungroup(GameObject* group)
{
    if (!group || IsPrefabLocked(group))
    {
        return;
    }
    GameObject* parent = group->GetParent();
    std::vector<std::shared_ptr<Undo>> actions;
    // UndoGroup undoes backwards: the (then empty) group comes back first, then the children go back into it, first
    // child first so they keep their order
    const std::vector<GameObject*> children = group->GetChildren();
    for (auto it = children.rbegin(); it != children.rend(); ++it)
    {
        actions.push_back(std::make_shared<UndoSetParent>(*it, group));
    }
    for (GameObject* child : children)
    {
        child->SetParent(parent);
    }
    // Recorded once the group is empty, restoring it must not bring copies of the children back
    actions.push_back(std::make_shared<UndoDeleteGameObject>(std::vector<GameObject*>{ group }));
    AddUndoAction(std::make_shared<UndoGroup>(std::move(actions)));
    if (m_currentGroupId == group->GetId())
    {
        m_currentGroupId = 0;
    }
    m_objectSelector.SetSelectedGameObject(nullptr);
    ObjectManager::GetInstance()->Destroy(group);
}

void Editor::SetEnabledWithUndo(const std::vector<GameObject*>& objects, bool enabled)
{
    std::vector<GameObject*> changed;
    for (GameObject* object : objects)
    {
        if (object->IsEnabled() != enabled)
        {
            changed.push_back(object);
        }
    }
    if (changed.empty())
    {
        return;
    }
    AddUndoAction(std::make_shared<UndoSetEnabled>(changed));
    for (GameObject* object : changed)
    {
        object->SetEnabled(enabled);
    }
}

void Editor::GameObjectsWindow()
{
    if (ImGui::Begin("Game Objects"))
    {
        HierarchyPanel();
    }
    ImGui::End();
}

void Editor::HierarchyPanel()
{
    {
        ImGuiTextFilter& filter = m_hierarchyFilter;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##Search", "\xef\x80\x82  Search", filter.InputBuf, IM_ARRAYSIZE(filter.InputBuf))) // ICON_FA_MAGNIFYING_GLASS
        {
            filter.Build();
        }

        // Roots in creation order, the order of the scene file
        std::vector<GameObject*> roots;
        for (const auto& gameObject : ObjectManager::GetInstance()->GetGameObjects())
        {
            // Names starting with "__" are internal objects (prefab preview light, sound emitters)
            // Disabled objects are listed (greyed), ones a script destroyed while playing are not
            if (gameObject->GetParent() == nullptr && !gameObject->IsRemoved() && gameObject->GetName().rfind("__", 0) != 0)
            {
                roots.push_back(gameObject.get());
            }
        }
        std::sort(roots.begin(), roots.end(), [](GameObject* a, GameObject* b) { return a->GetCreationIndex() < b->GetCreationIndex(); });

        // The list remembers the active object after drawing, a different one now was selected somewhere else
        GameObject* active = m_objectSelector.SelectedGameObject();
        if (active != m_hierarchyLastActive)
        {
            m_hierarchyReveal = active;
        }

        const size_t selectedCount = m_objectSelector.GetSelectedGameObjects().size();
        if (selectedCount > 1)
        {
            ImGui::TextDisabled("%zu selected", selectedCount);
        }
        // Where new objects go, with a button to stop putting them there
        if (GameObject* currentGroup = GetCurrentGroup())
        {
            ImGui::TextDisabled("\xef\x81\xbc New objects go into"); // ICON_FA_FOLDER_OPEN
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.4f, 1.0f), "%s", currentGroup->GetName().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("\xef\x80\x8d##StopCurrentGroup")) // ICON_FA_XMARK
            {
                SetCurrentGroup(nullptr);
            }
            ImGui::SetItemTooltip("New objects go to the top of the hierarchy again");
        }

        m_hierarchyRows.clear();
        if (ImGui::BeginChild("HierarchyRows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None))
        {
            ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 14.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4.0f, 3.0f));
            if (ImGui::BeginTable("##Hierarchy", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_NoBordersInBody | ImGuiTableFlags_PadOuterX))
            {
                ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Components", ImGuiTableColumnFlags_WidthFixed, 76.0f);
                for (GameObject* root : roots)
                {
                    GameObjectListItem(root, filter);
                }
                ImGui::EndTable();
            }
            ImGui::PopStyleVar(2);

            // The empty space below the rows: clicking deselects, dropping moves objects back to the scene root
            const ImVec2 rest = ImGui::GetContentRegionAvail();
            ImGui::InvisibleButton("##HierarchyEmpty", ImVec2(std::max(rest.x, 1.0f), std::max(rest.y, 40.0f)));
            if (ImGui::IsItemClicked() && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift)
            {
                m_objectSelector.SetSelectedGameObject(nullptr);
            }
            if (ImGui::BeginDragDropTarget())
            {
                if (ImGui::AcceptDragDropPayload(HierarchyPayload()))
                {
                    m_hierarchyAction = HierarchyAction::DropOnRoot;
                }
                ImGui::EndDragDropTarget();
            }
            if (ImGui::BeginPopupContextItem("##HierarchyEmptyContext"))
            {
                if (ImGui::MenuItem("Create Group", nullptr, false, !IsStructureLocked()))
                {
                    m_hierarchyAction = HierarchyAction::CreateGroup;
                    m_hierarchyActionTarget = nullptr;
                }
                if (GetCurrentGroup() && ImGui::MenuItem("Stop Adding To Current Group"))
                {
                    SetCurrentGroup(nullptr);
                }
                ImGui::EndPopup();
            }
        }
        ImGui::EndChild();

        // Keys while the hierarchy has focus: Ctrl+A selects every row, Escape deselects
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput)
        {
            if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
            {
                m_objectSelector.SetSelectedGameObject(nullptr);
                for (GameObject* row : m_hierarchyRows)
                {
                    m_objectSelector.AddToSelection(row);
                }
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            {
                m_objectSelector.SetSelectedGameObject(nullptr);
            }
            if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_G, false) && selectedCount > 0 && !IsStructureLocked())
            {
                m_hierarchyAction = HierarchyAction::GroupSelection;
            }
        }

        // A click on an object of a multi selection selects only it, unless the mouse was dragged (moving the selection)
        if (m_hierarchyPendingClick && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            const float threshold = ImGui::GetIO().MouseDragThreshold;
            if (ObjectManager::GetInstance()->IsAlive(m_hierarchyPendingClick) && ImGui::GetIO().MouseDragMaxDistanceSqr[0] < threshold * threshold)
            {
                m_objectSelector.SetSelectedGameObject(m_hierarchyPendingClick);
            }
            m_hierarchyPendingClick = nullptr;
        }
    }
    m_hierarchyRowsLast = m_hierarchyRows;
    // Selections made by the list itself do not scroll it
    m_hierarchyLastActive = m_objectSelector.SelectedGameObject();

    // Actions from the rows run now that nothing is drawing them
    GameObject* target = m_hierarchyActionTarget;
    if (target && !ObjectManager::GetInstance()->IsAlive(target))
    {
        target = nullptr;
    }
    switch (m_hierarchyAction)
    {
    case HierarchyAction::Frame:
        FocusSelection();
        break;
    case HierarchyAction::Duplicate:
        m_objectSelector.DuplicateSelected(this);
        break;
    case HierarchyAction::Delete:
        m_objectSelector.DeleteSelected(this);
        break;
    case HierarchyAction::Unparent:
    case HierarchyAction::DropOnRoot:
        ReparentSelection(nullptr);
        break;
    case HierarchyAction::DropOn:
        if (target)
        {
            ReparentSelection(target);
        }
        break;
    case HierarchyAction::CreateGroup:
        CreateGroup(target, false);
        break;
    case HierarchyAction::GroupSelection:
        CreateGroup(nullptr, true);
        break;
    case HierarchyAction::Ungroup:
        if (target)
        {
            Ungroup(target);
        }
        break;
    case HierarchyAction::ToggleEnabled:
        if (target)
        {
            // The eye of a selected row switches the whole selection, like the other row actions
            std::vector<GameObject*> objects = { target };
            if (m_objectSelector.IsGameObjectSelected(target))
            {
                objects = m_objectSelector.GetSelectedGameObjects();
            }
            SetEnabledWithUndo(objects, !target->IsEnabled());
        }
        break;
    case HierarchyAction::CreateChild:
        if (target)
        {
            GameObject* child = ObjectManager::GetInstance()->CreateObject("GameObject");
            child->SetPosition(target->GetWorldMatrix().GetPosition());
            child->SetParent(target);
            AddUndoAction(std::make_shared<UndoCreateGameObject>(child));
            m_objectSelector.SetSelectedGameObject(child);
        }
        break;
    default:
        break;
    }
    m_hierarchyAction = HierarchyAction::None;
    m_hierarchyActionTarget = nullptr;
}

void Editor::GameObjectListItem(GameObject* gameObject, const ImGuiTextFilter& filter)
{
    const bool filtering = filter.IsActive();
    // While searching, parents of matching objects are shown (and opened) so the matches can be found in place
    if (filtering && !HierarchyMatches(gameObject, filter))
    {
        return;
    }
    m_hierarchyRows.push_back(gameObject);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);

    // Objects a script destroyed while playing are gone until the reset
    std::vector<GameObject*> children = gameObject->GetChildren();
    children.erase(std::remove_if(children.begin(), children.end(), [](GameObject* child) { return child->IsRemoved(); }), children.end());
    const bool selected = m_objectSelector.IsGameObjectSelected(gameObject);
    // Overlap: the eye button on the right of the row gets its clicks
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_DrawLinesToNodes | ImGuiTreeNodeFlags_AllowOverlap;
    if (selected)
    {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    if (children.empty())
    {
        flags |= ImGuiTreeNodeFlags_Leaf;
    }
    const bool revealInside = m_hierarchyReveal && m_hierarchyReveal != gameObject && m_hierarchyReveal->HasGameObjectInParentHierarchy(gameObject);
    if (filtering || revealInside)
    {
        ImGui::SetNextItemOpen(true);
    }
    // The label is drawn after the node, so the icon and the name can have their own colors
    const bool open = ImGui::TreeNodeEx(gameObject, flags, "");
    const bool toggled = ImGui::IsItemToggledOpen();
    const bool rowHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
    if (gameObject == m_hierarchyReveal)
    {
        ImGui::SetScrollHereY(0.5f);
        m_hierarchyReveal = nullptr;
    }

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !toggled)
    {
        HierarchyClick(gameObject);
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !toggled)
    {
        m_hierarchyAction = HierarchyAction::Frame;
    }
    // Right click works on the selection, a row that is not part of it becomes the selection
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !selected)
    {
        m_objectSelector.SetSelectedGameObject(gameObject);
        m_hierarchyAnchor = gameObject;
    }
    if (ImGui::BeginPopupContextItem("##HierarchyContext"))
    {
        const bool locked = IsTransformLocked(gameObject) || IsStructureLocked();
        if (ImGui::MenuItem("Frame", "F"))
        {
            m_hierarchyAction = HierarchyAction::Frame;
        }
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !locked))
        {
            m_hierarchyAction = HierarchyAction::Duplicate;
        }
        if (ImGui::MenuItem("Delete", "Del", false, !locked))
        {
            m_hierarchyAction = HierarchyAction::Delete;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Create Empty Child", nullptr, false, !IsPrefabLocked(gameObject) && !IsStructureLocked()))
        {
            m_hierarchyAction = HierarchyAction::CreateChild;
            m_hierarchyActionTarget = gameObject;
        }
        if (ImGui::MenuItem("Unparent", nullptr, false, gameObject->GetParent() != nullptr && !locked))
        {
            m_hierarchyAction = HierarchyAction::Unparent;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Enabled", nullptr, gameObject->IsEnabled()))
        {
            m_hierarchyAction = HierarchyAction::ToggleEnabled;
            m_hierarchyActionTarget = gameObject;
        }
        ImGui::SetItemTooltip("Off: this object and everything under it is hidden, not updated and doesn't collide");
        if (ImGui::MenuItem("Group Selected", "Ctrl+G", false, !locked))
        {
            m_hierarchyAction = HierarchyAction::GroupSelection;
        }
        if (gameObject->IsGroup())
        {
            if (ImGui::MenuItem("Create Group Inside", nullptr, false, !IsPrefabLocked(gameObject) && !IsStructureLocked()))
            {
                m_hierarchyAction = HierarchyAction::CreateGroup;
                m_hierarchyActionTarget = gameObject;
            }
            const bool current = GetCurrentGroup() == gameObject;
            if (ImGui::MenuItem("Add New Objects Here", nullptr, current, !m_editingPrefab))
            {
                SetCurrentGroup(current ? nullptr : gameObject);
            }
            ImGui::SetItemTooltip("Objects made from the Create menu, dropped models and prefabs and new brushes go into this group");
            if (ImGui::MenuItem("Ungroup", nullptr, false, !locked))
            {
                m_hierarchyAction = HierarchyAction::Ungroup;
                m_hierarchyActionTarget = gameObject;
            }
        }
        else if (ImGui::MenuItem("Create Group", nullptr, false, !IsStructureLocked()))
        {
            m_hierarchyAction = HierarchyAction::CreateGroup;
            m_hierarchyActionTarget = nullptr;
        }
        if (CanCreatePrefabFrom(gameObject))
        {
            ImGui::Separator();
            if (ImGui::MenuItem("Create Prefab From Object"))
            {
                CreatePrefabFrom(gameObject);
            }
            ImGui::SetItemTooltip("Saves a copy of this object and its children as a new prefab");
        }
        ImGui::EndPopup();
    }

    // Dragging moves the whole selection, a row that is not selected is selected first
    if (!IsTransformLocked(gameObject) && !IsStructureLocked() && ImGui::BeginDragDropSource())
    {
        if (!selected)
        {
            m_objectSelector.SetSelectedGameObject(gameObject);
            m_hierarchyAnchor = gameObject;
        }
        m_hierarchyPendingClick = nullptr;
        ImGui::SetDragDropPayload(HierarchyPayload(), nullptr, 0);
        const size_t count = m_objectSelector.GetSelectedGameObjects().size();
        if (count > 1)
        {
            ImGui::Text("Move %zu objects", count);
        }
        else
        {
            ImGui::Text("Move %s", gameObject->GetName().c_str());
        }
        ImGui::EndDragDropSource();
    }
    const bool isPrefabObject = IsPrefabLocked(gameObject);
    if (!isPrefabObject && !IsStructureLocked() && ImGui::BeginDragDropTarget())
    {
        if (ImGui::AcceptDragDropPayload(HierarchyPayload()))
        {
            m_hierarchyAction = HierarchyAction::DropOn;
            m_hierarchyActionTarget = gameObject;
        }
        ImGui::EndDragDropTarget();
    }

    // Icon and name
    const Component* primary = nullptr;
    const char* glyph = nullptr;
    ImU32 iconColor = 0;
    GetHierarchyIcon(gameObject, primary, glyph, iconColor);
    if (gameObject->IsGroup())
    {
        glyph = open && !children.empty() ? "\xef\x81\xbc" : "\xef\x81\xbb"; // ICON_FA_FOLDER_OPEN : ICON_FA_FOLDER
        iconColor = IM_COL32(235, 190, 95, 255);
    }
    // Disabled objects (and everything under them) are greyed out
    const bool enabledInHierarchy = gameObject->IsEnabledInHierarchy();
    if (!enabledInHierarchy)
    {
        iconColor = (iconColor & 0x00FFFFFF) | (90u << 24);
    }
    ImGui::SameLine(0.0f, 2.0f);
    const float iconX = ImGui::GetCursorPosX();
    const float iconWidth = ImGui::GetFontSize() * 1.25f;
    ImGui::SetCursorPosX(iconX + (iconWidth - ImGui::CalcTextSize(glyph).x) * 0.5f);
    ImGui::PushStyleColor(ImGuiCol_Text, iconColor);
    ImGui::TextUnformatted(glyph);
    ImGui::PopStyleColor();
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorPosX(iconX + iconWidth + 4.0f);
    // Prefab instances are tinted, their contents can not be rearranged in the scene. Matches of a search are bright,
    // the parents shown around them dim
    ImVec4 nameColor = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    if (isPrefabObject)
    {
        nameColor = ImVec4(0.45f, 0.75f, 1.0f, 1.0f);
    }
    if (filtering && !filter.PassFilter(gameObject->GetName().c_str()))
    {
        nameColor.w *= 0.45f;
    }
    if (!enabledInHierarchy)
    {
        nameColor.w *= 0.4f;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, nameColor);
    ImGui::TextUnformatted(gameObject->GetName().c_str());
    ImGui::PopStyleColor();
    if (gameObject->IsGroup() && gameObject->GetId() == m_currentGroupId && !m_editingPrefab)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("(current)");
        ImGui::SetItemTooltip("New objects go into this group");
    }

    // On / off: always shown on groups and on disabled objects, on other rows while the mouse is over them
    ImGui::TableSetColumnIndex(1);
    const bool showEye = gameObject->IsGroup() || !gameObject->IsEnabled() || rowHovered;
    ImGui::PushID(gameObject);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, showEye ? ImGui::GetStyleColorVec4(gameObject->IsEnabled() ? ImGuiCol_Text : ImGuiCol_TextDisabled) : ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(1.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    if (ImGui::SmallButton(gameObject->IsEnabled() ? "\xef\x81\xae" : "\xef\x81\xb0")) // ICON_FA_EYE : ICON_FA_EYE_SLASH
    {
        m_hierarchyAction = HierarchyAction::ToggleEnabled;
        m_hierarchyActionTarget = gameObject;
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    if (showEye)
    {
        ImGui::SetItemTooltip(gameObject->IsEnabled() ? "Disable (hides it and everything under it)" : "Enable");
    }
    ImGui::PopID();
    bool first = false;
    for (const auto& component : gameObject->GetComponents())
    {
        const char* componentGlyph = component->GetIconGlyph();
        if (component.get() == primary || componentGlyph == nullptr)
        {
            continue;
        }
        if (!first)
        {
            ImGui::SameLine(0.0f, 4.0f);
        }
        first = false;
        ImVec4 color = ImGui::ColorConvertU32ToFloat4(component->GetIconColor());
        color.w *= 0.6f;
        ImGui::TextColored(color, "%s", componentGlyph);
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", component->GetComponentName().c_str());
        }
    }

    if (open)
    {
        for (GameObject* child : children)
        {
            GameObjectListItem(child, filter);
        }
        ImGui::TreePop();
    }
}


bool Editor::EditTransform(Math::Matrix& matrix, bool translateOnly)
{
    static float snap[3] = { 1.f, 1.f, 1.f };

    // Typing a name somewhere must not switch the gizmo
    // ImGui's keys, the prefab editor's OS window doesn't send the engine's input (that is the game's)
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::GetIO().WantTextInput)
    {
        if (ImGui::IsKeyDown(ImGuiKey_W))
            m_currentGizmoOperation = ImGuizmo::TRANSLATE;
        if (ImGui::IsKeyDown(ImGuiKey_E))
            m_currentGizmoOperation = ImGuizmo::ROTATE_X | ImGuizmo::ROTATE_Y | ImGuizmo::ROTATE_Z;
        if (ImGui::IsKeyDown(ImGuiKey_R))
            m_currentGizmoOperation = ImGuizmo::SCALE;        
    }
    
    ImGuizmo::SetRect(Render::GetViewportPosition().x, Render::GetViewportPosition().y, Render::GetViewportSizef().x, Render::GetViewportSizef().y);

    // The level builder snaps moves to its grid, turns to 15 degrees and scaling to quarters
    float gridSnap[3];
    const float* activeSnap = m_useSnap ? &snap[0] : NULL;
    if (m_gizmoGridSnap > 0.0f && !m_editingPrefab)
    {
        const float value = translateOnly || m_currentGizmoOperation == ImGuizmo::TRANSLATE ? m_gizmoGridSnap : m_currentGizmoOperation == ImGuizmo::SCALE ? 0.25f : 15.0f;
        gridSnap[0] = gridSnap[1] = gridSnap[2] = value;
        activeSnap = gridSnap;
    }

    // Every view's gizmo has its own id, ImGuizmo moves the one that was grabbed. The scene's keeps the default id
    if (m_gizmoId != 0)
    {
        ImGuizmo::PushID(m_gizmoId);
    }
    bool isUsingGuizmo = ImGuizmo::Manipulate(
        Render::GetViewMatrix().Data(),
        Render::GetProjectionMatrix().Data(),
        translateOnly ? ImGuizmo::TRANSLATE : m_currentGizmoOperation,
        translateOnly ? ImGuizmo::WORLD : m_currentGizmoMode,
        matrix.Data(),
        NULL,
        activeSnap
    );
    m_gizmoHovered = ImGuizmo::IsOver();
    m_gizmoInUse = ImGuizmo::IsUsing();
    if (m_gizmoId != 0)
    {
        ImGuizmo::PopID();
    }

    return isUsingGuizmo;
}

void Editor::OpenTerrainEditor(TerrainComponent* terrainComponent)
{
    m_terrainEditor = std::make_shared<TerrainEditor>(terrainComponent);
    // The rest of the editor is hidden, so is its history. Paint strokes stay undoable after closing
    CommitPendingEdits();
    m_undoFloorBeforeTerrainEditor = m_undoFloor;
    m_undoFloor = m_undoStack.size();
}

void Editor::DeselectSelectedResource()
{
    m_selectedResource = nullptr;
    m_selectedAssetPath.clear();
    m_selectedAssetType = ResourceType::Num;
    m_selectedAssetText.clear();
}

void Editor::OpenAsset(const std::filesystem::path& path, ResourceType type, std::shared_ptr<Resource> resource)
{
    switch (type)
    {
    case ResourceType::Prefab:
        if (auto prefab = std::dynamic_pointer_cast<Prefab>(resource))
        {
            m_prefabEditor.Open(prefab);
        }
        break;
    case ResourceType::Effect:
        if (auto effect = std::dynamic_pointer_cast<EffectAsset>(resource))
        {
            m_prefabEditor.Open(effect);
        }
        break;
    case ResourceType::Scene:
        m_pendingScene = path;
        break;
    case ResourceType::Material:
    case ResourceType::Model:
        // Edited in the engine, show them in the asset window
        ImGui::SetWindowFocus("Edit Asset");
        break;
    default:
        EditorUtils::OpenWithDefaultApp(path, type == ResourceType::Script || type == ResourceType::Shader);
        break;
    }
}

bool Editor::PrepareSceneChange(const char* title)
{
    if (m_started || m_terrainEditor)
    {
        Logger::Warning("Stop the simulation and close other editors before changing the scene");
        return false;
    }

    const int result = MessageBoxA(
        NULL,
        "Save the current scene first?",
        title,
        MB_ICONQUESTION | MB_YESNOCANCEL
    );
    if (result == IDCANCEL)
    {
        return false;
    }
    if (result == IDYES)
    {
        IOManager::SaveSpectralScene(IOManager::CurrentSceneName);
        ResourceManager::GetInstance()->SaveResources();
    }

    // Nothing may keep pointers to the objects that are about to be destroyed
    m_objectSelector.SetSelectedGameObject(nullptr);
    m_viewportIcons.clear();
    TruncateUndoStack(0);
    m_undoFloor = 0;

    // Loading a scene adds its objects, so clear the current one first. Editor objects start with "__"
    std::vector<GameObject*> rootObjects;
    for (const auto& gameObject : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (gameObject->GetParent() == nullptr && gameObject->GetName().rfind("__", 0) != 0)
        {
            rootObjects.push_back(gameObject.get());
        }
    }
    for (GameObject* gameObject : rootObjects)
    {
        if (ObjectManager::GetInstance()->IsAlive(gameObject))
        {
            ObjectManager::GetInstance()->Destroy(gameObject);
        }
    }
    return true;
}

void Editor::OpenScene(const std::filesystem::path& scenePath)
{
    if (!PrepareSceneChange("Open Scene"))
    {
        return;
    }
    const auto sceneFolder = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder;
    m_currentGroupId = 0;
    IOManager::LoadSpectralScene(scenePath.lexically_relative(sceneFolder).string());
}

void Editor::NewScene()
{
    if (!PrepareSceneChange("New Scene"))
    {
        return;
    }
    m_currentGroupId = 0;
    // A name that is not taken yet, the scene is created on disk when it is saved
    const auto sceneFolder = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder;
    std::string name = "NewScene";
    for (int i = 2; std::filesystem::exists(sceneFolder / (name + ".json")); i++)
    {
        name = "NewScene" + std::to_string(i);
    }
    IOManager::CurrentSceneName = name;
    IOManager::CreateDefaultScene();
    Logger::Info("New scene {}, it is saved as {}.json", name, name);
}

void Editor::FocusSelection()
{
    Math::Vector3 min(FLT_MAX, FLT_MAX, FLT_MAX), max(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    auto include = [&](const Math::Vector3& point)
    {
        min = Math::Vector3(std::min(min.x, point.x), std::min(min.y, point.y), std::min(min.z, point.z));
        max = Math::Vector3(std::max(max.x, point.x), std::max(max.y, point.y), std::max(max.z, point.z));
    };
    for (GameObject* object : m_objectSelector.GetSelectedGameObjects())
    {
        const Math::Matrix& world = object->GetWorldMatrix();
        include(world.GetPosition());
        if (auto brush = object->GetComponentOfType<BrushComponent>())
        {
            for (size_t solid = 0; solid < brush->GetSolids().size(); solid++)
            {
                for (const Brush::Polygon& polygon : brush->GetWorldPolygons(solid))
                {
                    for (const Math::Vector3& vertex : polygon.Vertices)
                    {
                        include(vertex);
                    }
                }
            }
        }
        else if (auto meshComponent = object->GetComponentOfType<MeshComponent>(); meshComponent && meshComponent->GetMesh())
        {
            const Math::Vector3 boundsMin = meshComponent->GetMesh()->GetBoundingBoxMin();
            const Math::Vector3 boundsMax = meshComponent->GetMesh()->GetBoundingBoxMax();
            for (int corner = 0; corner < 8; corner++)
            {
                include(Math::Vector3(corner & 1 ? boundsMax.x : boundsMin.x, corner & 2 ? boundsMax.y : boundsMin.y, corner & 4 ? boundsMax.z : boundsMin.z).Transform(world));
            }
        }
    }
    if (min.x > max.x)
    {
        return;
    }
    // Keeps the view direction and backs off until the selection fits
    const Math::Vector3 center = (min + max) * 0.5f;
    const float distance = std::max(4.0f, (max - min).Length() * 1.2f);
    m_editorCameraController.LookAt(center - Render::GetCameraDirection() * distance, center);
}

void Editor::SaveScene()
{
    if (m_started)
    {
        return;
    }
    IOManager::SaveSpectralScene(IOManager::CurrentSceneName);
    ResourceManager::GetInstance()->SaveResources();
    Logger::Info("Saved scene {}", IOManager::CurrentSceneName);
}

void Editor::DrawComponentGizmos()
{
    for (const auto& gameObject : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (!gameObject->IsActive() || gameObject->GetName().rfind("__", 0) == 0)
        {
            continue;
        }
        const bool selected = m_objectSelector.IsGameObjectSelected(gameObject.get()) || m_objectSelector.IsAnyParentSelected(gameObject.get());
        for (const auto& component : gameObject->GetComponents())
        {
            component->DrawGizmos(selected);
        }
    }
}

// Components that are invisible or easy to miss get an icon in the viewport, lower is preferred when an object has several
static int GetViewportIconPriority(Component::Type type)
{
    switch (type)
    {
    case Component::Type::Light:       return 0;
    case Component::Type::Camera:      return 1;
    case Component::Type::AudioSource: return 2;
    case Component::Type::Particle:    return 3;
    case Component::Type::Script:      return 4;
    case Component::Type::ReflectionProbe: return 5;
    case Component::Type::GIVolume:    return 6;
    case Component::Type::NavMeshBounds: return 7;
    default:                           return -1;
    }
}

void Editor::DrawViewportIcons()
{
    m_viewportIcons.clear();

    ImFont* iconFont = RenderManager::GetInstance()->GetGuiManager()->GetIconFont();
    if (iconFont == nullptr)
    {
        iconFont = ImGui::GetFont();
    }

    struct IconDraw
    {
        ViewportIcon Icon;
        Component* Component;
    };
    std::vector<IconDraw> icons;

    const Math::Vector3 cameraPosition = Render::GetCameraPosition();
    for (const auto& gameObject : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (!gameObject->IsActive() || gameObject->GetName().rfind("__", 0) == 0)
        {
            continue;
        }

        Component* iconComponent = nullptr;
        int bestPriority = INT_MAX;
        for (const auto& component : gameObject->GetComponents())
        {
            const int priority = GetViewportIconPriority(component->GetComponentType());
            if (priority >= 0 && priority < bestPriority)
            {
                bestPriority = priority;
                iconComponent = component.get();
            }
        }
        if (iconComponent == nullptr)
        {
            continue;
        }

        const Math::Vector3 position = gameObject->GetWorldMatrix().GetPosition();
        Math::Vector2 screenPosition;
        if (!EditorUtils::WorldToScreen(position, screenPosition))
        {
            continue;
        }
        icons.push_back({ { gameObject.get(), ImVec2(screenPosition.x, screenPosition.y), 13.0f, (position - cameraPosition).Length() }, iconComponent });
    }

    // Far icons first so the closest end up on top
    std::sort(icons.begin(), icons.end(), [](const IconDraw& a, const IconDraw& b) { return a.Icon.Distance > b.Icon.Distance; });

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImVec2 mousePosition = ImGui::GetMousePos();
    const ViewportIcon* hoveredIcon = nullptr;
    for (const IconDraw& icon : icons)
    {
        const ImVec2& center = icon.Icon.Position;
        const float radius = icon.Icon.Radius;
        const bool selected = m_objectSelector.IsGameObjectSelected(icon.Icon.Object);
        const float dx = mousePosition.x - center.x;
        const float dy = mousePosition.y - center.y;
        const bool hovered = m_isViewportHovered && (dx * dx + dy * dy) <= radius * radius;

        drawList->AddCircleFilled(center, radius, hovered ? IM_COL32(55, 55, 65, 230) : IM_COL32(25, 25, 30, 200), 24);
        drawList->AddCircle(center, radius, selected ? IM_COL32(255, 190, 60, 255) : IM_COL32(255, 255, 255, hovered ? 140 : 50), 24, selected ? 2.0f : 1.0f);

        const char* glyph = icon.Component->GetIconGlyph();
        if (glyph)
        {
            const float glyphSize = 15.0f;
            const ImVec2 glyphExtent = iconFont->CalcTextSizeA(glyphSize, FLT_MAX, 0.0f, glyph);
            drawList->AddText(iconFont, glyphSize, ImVec2(floorf(center.x - glyphExtent.x * 0.5f), floorf(center.y - glyphExtent.y * 0.5f)), icon.Component->GetIconColor(), glyph);
        }

        m_viewportIcons.push_back(icon.Icon);
        if (hovered)
        {
            hoveredIcon = &m_viewportIcons.back();
        }
    }

    if (hoveredIcon && !ImGuizmo::IsUsingAny())
    {
        ImGui::SetTooltip("%s", hoveredIcon->Object->GetName().c_str());
    }
}

static bool RaycastSubMesh(const SubMesh& subMesh, const Math::Matrix& matrix, const Math::Vector3& origin, const Math::Vector3& direction, float& distance, int* materialIndex)
{
    bool hit = false;
    if (subMesh.m_mesh)
    {
        float subMeshDistance = std::numeric_limits<float>::max();
        if (Intersection::MeshTriangles(subMesh.m_mesh.get(), subMesh.m_localMatrix * matrix, origin, direction, subMeshDistance) && subMeshDistance < distance)
        {
            distance = subMeshDistance;
            hit = true;
            if (materialIndex)
            {
                *materialIndex = subMesh.m_materialIndex;
            }
        }
    }
    for (const auto& child : subMesh.m_submeshes)
    {
        hit |= RaycastSubMesh(child, matrix, origin, direction, distance, materialIndex);
    }
    return hit;
}

bool Editor::RaycastScene(const Math::Vector3& origin, const Math::Vector3& direction, float& distance, GameObject*& hitObject, int* materialIndex)
{
    distance = std::numeric_limits<float>::max();
    hitObject = nullptr;
    for (const auto& gameObject : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (!gameObject->IsActive() || gameObject->GetName().rfind("__", 0) == 0)
        {
            continue;
        }
        if (auto meshComponent = gameObject->GetComponentOfType<MeshComponent>(); meshComponent && meshComponent->GetMesh())
        {
            if (RaycastSubMesh(meshComponent->GetMesh()->m_root, gameObject->GetWorldMatrix(), origin, direction, distance, materialIndex))
            {
                hitObject = gameObject.get();
            }
        }
        else if (auto brushComponent = gameObject->GetComponentOfType<BrushComponent>())
        {
            float brushDistance = 0.0f;
            int solid = -1, face = -1;
            if (brushComponent->Raycast(origin, direction, brushDistance, solid, face) && brushDistance < distance)
            {
                distance = brushDistance;
                hitObject = gameObject.get();
            }
        }
        else if (auto terrainComponent = gameObject->GetComponentOfType<TerrainComponent>())
        {
            float terrainDistance = 0.0f;
            if (terrainComponent->Raycast(origin, direction, std::min(distance, 5000.0f), terrainDistance) && terrainDistance < distance)
            {
                distance = terrainDistance;
                hitObject = gameObject.get();
            }
        }
    }
    return hitObject != nullptr;
}

void Editor::HandleViewportAssetDrop(const ImGuiPayload* payload)
{
    Math::Vector3 rayOrigin, rayDirection;
    if (!EditorUtils::CursorToWorldDirection(rayOrigin, rayDirection))
    {
        return;
    }

    const size_t itemCount = payload->DataSize / sizeof(FileItem);
    const FileItem* items = static_cast<const FileItem*>(payload->Data);
    // Textures and materials go on the brush face under the cursor, a seamless texture works on any face
    if (!m_editingPrefab)
    {
        for (size_t i = 0; i < itemCount; i++)
        {
            if (items[i].m_type == ResourceType::Texture || items[i].m_type == ResourceType::Material)
            {
                float sceneDistance = 0.0f;
                GameObject* closest = nullptr;
                if (RaycastScene(rayOrigin, rayDirection, sceneDistance, closest) && closest->GetComponentOfType<BrushComponent>() &&
                    m_levelBuilder.DropSurface(items[i].m_filename, payload->IsDelivery()))
                {
                    return;
                }
                break;
            }
        }
    }
    bool placesObjects = false;
    bool hasMaterial = false;
    for (size_t i = 0; i < itemCount; i++)
    {
        placesObjects |= items[i].m_type == ResourceType::Model || (items[i].m_type == ResourceType::Prefab && !m_editingPrefab);
        hasMaterial |= items[i].m_type == ResourceType::Material;
    }
    if (!placesObjects && !hasMaterial)
    {
        return;
    }

    float hitDistance = 0.0f;
    GameObject* hitObject = nullptr;
    int hitMaterialIndex = 0;
    const bool hit = RaycastScene(rayOrigin, rayDirection, hitDistance, hitObject, &hitMaterialIndex);

    // Place on what is under the cursor, else on the ground plane, else a bit in front of the camera
    Math::Vector3 placement;
    if (hit)
    {
        placement = rayOrigin + rayDirection * hitDistance;
    }
    else if (rayDirection.y < -0.0001f && -rayOrigin.y / rayDirection.y < 1000.0f)
    {
        placement = rayOrigin + rayDirection * (-rayOrigin.y / rayDirection.y);
    }
    else
    {
        placement = rayOrigin + rayDirection * 10.0f;
    }

    if (payload->IsPreview())
    {
        if (placesObjects)
        {
            const Math::Vector4 color(1.0f, 0.75f, 0.25f, 1.0f);
            Render::DrawWireCircle(placement, Math::Vector3(1.0f, 0.0f, 0.0f), Math::Vector3(0.0f, 0.0f, 1.0f), 0.5f, color);
            Render::DrawArrow(placement + Math::Vector3(0.0f, 1.5f, 0.0f), placement, color);
        }
        else if (hitObject && hitObject->GetComponentOfType<MeshComponent>())
        {
            DrawObjectOutline(hitObject, false);
        }
    }

    if (!payload->IsDelivery())
    {
        return;
    }

    GameObject* lastPlaced = nullptr;
    for (size_t i = 0; i < itemCount; i++)
    {
        const FileItem& item = items[i];
        switch (item.m_type)
        {
        case ResourceType::Material:
        {
            auto meshComponent = hitObject ? hitObject->GetComponentOfType<MeshComponent>() : nullptr;
            auto droppedMaterial = ResourceManager::GetInstance()->GetResource<DefaultMaterial>(item.m_filename);
            if (meshComponent && meshComponent->GetMesh() && droppedMaterial)
            {
                if (IsPrefabLocked(hitObject))
                {
                    Logger::Error("{} is part of a prefab instance, edit the prefab to change its materials", hitObject->GetName());
                    break;
                }
                // The material belongs to this object (saved with the scene), the model asset is shared by every object using it
                const std::string previousState = UndoComponent::SaveState(meshComponent.get());
                meshComponent->SetMaterialOverride("");
                meshComponent->SetMaterial(hitMaterialIndex, droppedMaterial);
                AddUndoAction(UndoComponent::Changed(hitObject, meshComponent.get(), previousState));
            }
            break;
        }
        case ResourceType::Model:
        {
            auto gameObject = ObjectManager::GetInstance()->CreateObject(item.m_filename);
            AddUndoAction(std::make_shared<UndoCreateGameObject>(gameObject));
            PlaceInCurrentGroup(gameObject);
            gameObject->SetPosition(placement);
            auto meshComponent = ComponentFactory::CreateComponent(gameObject, Component::Type::Mesh);
            std::static_pointer_cast<MeshComponent>(meshComponent)->SetMesh(ResourceManager::GetInstance()->GetResource<Model>(item.m_filename));
            gameObject->AddComponent(meshComponent);
            lastPlaced = gameObject;
            break;
        }
        case ResourceType::Prefab:
        {
            // A prefab can not hold instances of other prefabs
            if (m_editingPrefab)
            {
                break;
            }
            if (auto prefab = std::dynamic_pointer_cast<Prefab>(item.m_resource))
            {
                if (auto instance = PrefabEditor::Instantiate(prefab, placement))
                {
                    lastPlaced = instance;
                }
            }
            break;
        }
        default:
            break;
        }
    }
    if (lastPlaced)
    {
        m_objectSelector.SetSelectedGameObject(lastPlaced);
    }
}

GameObject* Editor::PickViewportIcon(const ImVec2& screenPosition)
{
    // Icons are stored far to near, the last hit is the closest
    for (auto it = m_viewportIcons.rbegin(); it != m_viewportIcons.rend(); ++it)
    {
        const float dx = screenPosition.x - it->Position.x;
        const float dy = screenPosition.y - it->Position.y;
        if (dx * dx + dy * dy <= it->Radius * it->Radius && ObjectManager::GetInstance()->IsAlive(it->Object))
        {
            return it->Object;
        }
    }
    return nullptr;
}



void Editor::PropertiesWindow()
{
    if (ImGui::Begin("Object Properties"))
    {
        ObjectPropertiesPanel();
    }
    ImGui::End();
    if (ImGui::Begin("Scene"))
    {
        SceneSettingsPanel();
    }
    ImGui::End();
}

void Editor::ObjectPropertiesPanel()
{
    {
        if (m_objectSelector.SelectedGameObject() != nullptr)
        {
            GameObject* selected = m_objectSelector.SelectedGameObject();
            // Prefab instances are found by name when a scene loads, they keep the prefab's name
            ImGui::BeginDisabled(IsPrefabLocked(selected));
            // On / off for the object and everything under it (saved with the scene, Lua SetEnabled)
            bool enabled = selected->IsEnabled();
            if (ImGui::Checkbox("##ObjectEnabled", &enabled))
            {
                SetEnabledWithUndo({ selected }, enabled);
            }
            ImGui::SetItemTooltip(enabled ? "Enabled. Off hides this object and everything under it" : "Disabled: hidden, not updated, doesn't collide");
            ImGui::SameLine();
            char nameBuffer[256];
            strncpy_s(nameBuffer, selected->GetName().c_str(), _TRUNCATE);
            if (ImGui::InputText("##ObjectName", nameBuffer, sizeof(nameBuffer)))
            {
                const std::string previousName = selected->GetName();
                RecordEdit(selected, [&]() { return std::make_shared<UndoRename>(selected, previousName); });
                MarkPlayEdit(selected);
                selected->SetName(nameBuffer);
            }
            ImGui::EndDisabled();
            ImGui::Text(std::to_string(selected->GetId()).c_str());
            if (selected->IsGroup())
            {
                ImGui::SameLine();
                ImGui::TextDisabled("Group");
                const bool current = GetCurrentGroup() == selected;
                ImGui::SameLine();
                if (ImGui::SmallButton(current ? "Stop Adding New Objects Here" : "Add New Objects Here") && !m_editingPrefab)
                {
                    SetCurrentGroup(current ? nullptr : selected);
                }
            }
            if (!selected->IsEnabledInHierarchy() && selected->IsEnabled())
            {
                ImGui::TextDisabled("Off because a parent is disabled");
            }
            ImGui::Separator();
            ImGui::BeginDisabled(IsTransformLocked(selected));
            TransformWindow();
            ImGui::EndDisabled();
            if (IsTransformLocked(selected))
            {
                ImGui::TextDisabled("Part of a prefab, move the prefab instance instead");
            }
            ImGui::Separator();

            GameObjectComponentWindow();
        }
    }
}

void Editor::SceneSettingsPanel()
{
    {
        auto& scene = SceneManager::GetInstance()->GetCurrentScene();
        const Scene::LightingSettings previousSettings = scene.GetLightingSettings();
        ImGui::Text("Ambient Lighting");
        ImGui::ColorPicker4("Ambient Lighting", scene.GetLightingSettings().AmbientLight.Data(), ColorPickerMask);
        ImGui::DragFloat("Ambient Lighting Intensity", &scene.GetLightingSettings().AmbientLight.w, 0.005f, 0.0f, 1.0f);
        ImGui::Separator();
        ImGui::Text("Fog Color");
        ImGui::ColorPicker4("Fog Color", scene.GetLightingSettings().FogColor.Data(), ColorPickerMask);
        ImGui::DragFloat("Fog Intensity", &scene.GetLightingSettings().FogColor.w, 0.005f, 0.0f, 1.0f);


        ImGui::SeparatorText("Sun Shadows");
        ImGui::SliderFloat("Shadow Distance", &scene.GetLightingSettings().ShadowDistance, 10.0f, 1000.0f, "%.0f m");
        ImGui::SetItemTooltip("Sun shadows reach this far from the camera, split over %d cascades. Shorter is sharper", ShadowManager::CascadeCount);
        ImGui::SliderFloat("Cascade Split", &scene.GetLightingSettings().ShadowCascadeSplit, 0.0f, 1.0f);
        ImGui::SetItemTooltip("1 puts the cascades close to the camera (sharp nearby, blurry far away), 0 makes them equally long");
        ImGui::SeparatorText("Wind and Weather");
        {
            auto& settings = scene.GetLightingSettings();
            ImGui::SliderFloat("Wind Direction", &settings.WindDirection, 0.0f, 360.0f, "%.0f deg");
            ImGui::SetItemTooltip("Degrees around y, where the wind blows to. Trees, bushes and the terrain's grass follow it");
            ImGui::SliderFloat("Wind Strength", &settings.WindStrength, 0.0f, 3.0f);
            ImGui::SetItemTooltip("0 = calm, 1 = breeze, 2 = strong wind, 3 = storm");
            ImGui::SliderFloat("Gustiness", &settings.WindGustiness, 0.0f, 1.0f);
            ImGui::SetItemTooltip("How much gusts rolling through vary the wind, 0 = steady");
            ImGui::SliderFloat("Wetness", &settings.Wetness, 0.0f, 1.0f);
            ImGui::SetItemTooltip("Rain: vegetation turns darker and glossier");
            ImGui::SliderFloat("Snow", &settings.Snow, 0.0f, 1.0f);
            ImGui::SetItemTooltip("Snow on the upward facing parts of trees and bushes");
        }
        ImGui::SeparatorText("General");
        ImGui::SliderFloat("gamma", &scene.GetLightingSettings().gamma, 0.5f, 3.0f);

        ImGui::SeparatorText("Ambient Occlusion (SSAO)");
        ImGui::SliderFloat("SSAO Intensity", &scene.GetLightingSettings().SSAOIntensity, 0.0f, 5.0f);
        ImGui::SliderFloat("SSAO Radius", &scene.GetLightingSettings().SSAORadius, 0.0f, 3.0f);
        ImGui::SetItemTooltip("World units. 0 turns SSAO off");
        ImGui::SliderFloat("SSAO Bias", &scene.GetLightingSettings().SSAOBias, 0.0f, 0.2f);
        ImGui::SetItemTooltip("World units, raise it if flat surfaces get dark patches");

        ImGui::SeparatorText("Screen Space Reflections");
        ImGui::SliderFloat("SSR Intensity", &scene.GetLightingSettings().SSRIntensity, 0.0f, 1.0f);
        ImGui::SetItemTooltip("0 turns reflections off. Only smooth surfaces (roughness below 0.6) reflect");
        ImGui::SliderFloat("SSR Max Distance", &scene.GetLightingSettings().SSRMaxDistance, 1.0f, 200.0f);
        ImGui::SliderFloat("SSR Thickness", &scene.GetLightingSettings().SSRThickness, 0.02f, 2.0f);
        ImGui::SetItemTooltip("How thick objects are assumed to be behind their visible surface (world units)");

        ImGui::SeparatorText("Tonemapping and Bloom");
        {
            auto& settings = scene.GetLightingSettings();
            const char* tonemappers[] = { "AgX", "Clamp (old)" };
            ImGui::Combo("Tonemapper", &settings.Tonemapper, tonemappers, IM_ARRAYSIZE(tonemappers));
            ImGui::SetItemTooltip("AgX rolls bright colors off smoothly toward white. Clamp is what the engine did before, everything above 1 burns out");
            ImGui::DragFloat("Exposure", &settings.ExposureEV, 0.02f, -6.0f, 6.0f, "%.2f EV");
            ImGui::SetItemTooltip("In stops, +1 is twice as bright");
            ImGui::DragFloat("Editor Camera Exposure", &settings.EditorExposureEV, 0.02f, -10.0f, 10.0f, "%.2f EV");
            ImGui::SetItemTooltip("Stops added to the editor camera's view on top of Exposure, only while the game isn't playing.\n"
                "Brightens a dark scene for editing (the game camera's auto exposure doesn't run in the editor)");

            const auto& looks = ColorGrading::GetLooks();
            const char* currentLook = settings.LookPreset >= 0 && settings.LookPreset < static_cast<int>(looks.size()) ? looks[settings.LookPreset].Name : "Custom";
            if (ImGui::BeginCombo("Look", currentLook))
            {
                for (int i = 0; i < static_cast<int>(looks.size()); i++)
                {
                    if (ImGui::Selectable(looks[i].Name, settings.LookPreset == i))
                    {
                        settings.LookPreset = i;
                        settings.LookOffset = looks[i].Offset;
                        settings.LookSlope = looks[i].Slope;
                        settings.LookPower = looks[i].Power;
                        settings.LookSaturation = looks[i].Saturation;
                    }
                }
                ImGui::EndCombo();
            }
            // Editing the values by hand makes it a custom look
            bool lookEdited = false;
            if (ImGui::TreeNode("Look Settings"))
            {
                lookEdited |= ImGui::DragFloat3("Offset", settings.LookOffset.Data(), 0.002f, -0.2f, 0.2f);
                ImGui::SetItemTooltip("Added to every color, lifts or crushes the shadows");
                lookEdited |= ImGui::DragFloat3("Slope", settings.LookSlope.Data(), 0.005f, 0.0f, 2.0f);
                ImGui::SetItemTooltip("Multiplies every color, a per channel gain");
                lookEdited |= ImGui::DragFloat3("Power", settings.LookPower.Data(), 0.005f, 0.2f, 3.0f);
                ImGui::SetItemTooltip("Contrast: above 1 darkens the midtones, below 1 brightens them");
                lookEdited |= ImGui::DragFloat("Saturation", &settings.LookSaturation, 0.005f, 0.0f, 3.0f);
                ImGui::TreePop();
            }
            if (lookEdited)
            {
                settings.LookPreset = -1;
            }

            ImGui::SliderFloat("Bloom Intensity", &settings.BloomIntensity, 0.0f, 1.0f);
            ImGui::SetItemTooltip("How much of the blurred image is added on top, 0 turns bloom off");
            ImGui::SliderFloat("Bloom Threshold", &settings.BloomThreshold, 0.0f, 5.0f);
            ImGui::SetItemTooltip("Only parts brighter than this glow. 0 lets everything glow a little, like a real lens");
        }

        if (memcmp(&previousSettings, &scene.GetLightingSettings(), sizeof(Scene::LightingSettings)) != 0)
        {
            RecordEdit(&scene.GetLightingSettings(), [&]() { return std::make_shared<UndoSceneSettings>(previousSettings); });
        }
    }
}

void Editor::AssetSelectionEdit()
{
    if (ImGui::Begin("Edit Asset"))
    {
        // The last selected asset stays in the window until another one is selected
        const auto selectedItems = GetAssetBrowser()->GetSelectedItems();
        if (!selectedItems.empty() && selectedItems.front()->m_path != m_selectedAssetPath)
        {
            const FileItem* item = selectedItems.front();
            m_selectedAssetPath = item->m_path;
            m_selectedAssetType = item->m_type;
            m_selectedResource = item->m_resource;
            m_selectedAssetText.clear();
            m_selectedAssetTextTime = {};
        }

        std::error_code error;
        if (m_selectedAssetPath.empty() || !std::filesystem::exists(m_selectedAssetPath, error))
        {
            ImGui::TextDisabled("Select a file in the asset browser to see and edit it here");
        }
        else
        {
            AssetInspector();
        }
    }
    ImGui::End();
}

static std::string FormatFileSize(uintmax_t bytes)
{
    char buffer[64];
    if (bytes < 1024)
        snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    else if (bytes < 1024 * 1024)
        snprintf(buffer, sizeof(buffer), "%.1f KB", bytes / 1024.0);
    else
        snprintf(buffer, sizeof(buffer), "%.1f MB", bytes / (1024.0 * 1024.0));
    return buffer;
}

static std::string FormatFileTime(const std::filesystem::file_time_type& fileTime)
{
    const auto systemTime = std::chrono::clock_cast<std::chrono::system_clock>(fileTime);
    const std::time_t time = std::chrono::system_clock::to_time_t(systemTime);
    std::tm localTime{};
    localtime_s(&localTime, &time);
    char buffer[64];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &localTime);
    return buffer;
}

static const char* DxgiFormatName(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM:      return "RGBA8";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "RGBA8 sRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM:      return "BGRA8";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:  return "RGBA16F";
    case DXGI_FORMAT_R32G32B32A32_FLOAT:  return "RGBA32F";
    case DXGI_FORMAT_BC1_UNORM:           return "BC1";
    case DXGI_FORMAT_BC3_UNORM:           return "BC3";
    case DXGI_FORMAT_BC5_UNORM:           return "BC5";
    case DXGI_FORMAT_BC7_UNORM:           return "BC7";
    default:                              return "Other";
    }
}

static int CountSubMeshes(const SubMesh& subMesh)
{
    int count = subMesh.m_mesh ? 1 : 0;
    for (const auto& child : subMesh.m_submeshes)
    {
        count += CountSubMeshes(child);
    }
    return count;
}

static void InfoRow(const char* label, const std::string& value)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextDisabled("%s", label);
    ImGui::TableSetColumnIndex(1);
    ImGui::TextWrapped("%s", value.c_str());
}

void Editor::AssetInspector()
{
    const std::filesystem::path& path = m_selectedAssetPath;
    const ResourceType type = m_selectedAssetType;
    std::error_code error;

    // Header: big type icon, name and type
    {
        const FileIcon icon = GetFileIcon(type);
        ImFont* iconFont = RenderManager::GetInstance()->GetGuiManager()->GetIconFont();
        const float iconSize = 36.0f;
        const ImVec2 iconPosition = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(iconSize, iconSize));
        if (iconFont)
        {
            const ImVec2 glyphExtent = iconFont->CalcTextSizeA(iconSize, FLT_MAX, 0.0f, icon.Glyph);
            ImGui::GetWindowDrawList()->AddText(iconFont, iconSize, ImVec2(iconPosition.x + (iconSize - glyphExtent.x) * 0.5f, iconPosition.y + (iconSize - glyphExtent.y) * 0.5f), icon.Color, icon.Glyph);
        }
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::TextUnformatted(path.filename().string().c_str());
        if (m_selectedResource && m_selectedResource->IsUnsaved())
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "(unsaved)");
        }
        ImGui::TextDisabled("%s", GetResourceTypeName(type));
        ImGui::EndGroup();
    }

    if (ImGui::BeginTable("##AssetInfo", 2, ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        InfoRow("Path", path.lexically_relative(IOManager::ProjectDirectory).string());
        const auto fileSize = std::filesystem::file_size(path, error);
        if (!error)
        {
            InfoRow("Size", FormatFileSize(fileSize));
        }
        const auto writeTime = std::filesystem::last_write_time(path, error);
        if (!error)
        {
            InfoRow("Modified", FormatFileTime(writeTime));
        }
        ImGui::EndTable();
    }

    // Actions
    {
        const char* openLabel = nullptr;
        switch (type)
        {
        case ResourceType::Script:
        case ResourceType::Shader:  openLabel = "Open in Editor"; break;
        case ResourceType::Scene:   openLabel = "Open Scene"; break;
        case ResourceType::Prefab:  openLabel = "Open in Prefab Editor"; break;
        case ResourceType::Texture:
        case ResourceType::Audio:
        case ResourceType::Num:     openLabel = "Open"; break;
        default: break;
        }
        if (openLabel)
        {
            ImGui::BeginDisabled(m_started && (type == ResourceType::Scene || type == ResourceType::Prefab));
            if (ImGui::Button(openLabel))
            {
                OpenAsset(path, type, m_selectedResource);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (ImGui::Button("Show in Explorer"))
        {
            EditorUtils::ShowInExplorer(path);
        }
        if (m_selectedResource && m_selectedResource->IsUnsaved())
        {
            ImGui::SameLine();
            if (ImGui::Button("Save"))
            {
                m_selectedResource->Save();
                m_selectedResource->SetSaved();
            }
        }
    }

    switch (type)
    {
    case ResourceType::Texture:
    {
        auto texture = std::dynamic_pointer_cast<Texture>(m_selectedResource);
        if (!texture || !texture->GetTexture())
        {
            break;
        }
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetTexture()->GetDesc(&desc);

        ImGui::SeparatorText("Texture");
        if (ImGui::BeginTable("##TextureInfo", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            InfoRow("Resolution", std::to_string(desc.Width) + " x " + std::to_string(desc.Height));
            InfoRow("Mip levels", std::to_string(desc.MipLevels));
            InfoRow("Format", DxgiFormatName(desc.Format));
            ImGui::EndTable();
        }

        // Fit the preview to the window, keeping the aspect ratio
        const float availableWidth = ImGui::GetContentRegionAvail().x;
        const float aspect = desc.Width > 0 ? static_cast<float>(desc.Height) / static_cast<float>(desc.Width) : 1.0f;
        float previewWidth = std::min(availableWidth, 512.0f);
        float previewHeight = previewWidth * aspect;
        if (previewHeight > 512.0f)
        {
            previewHeight = 512.0f;
            previewWidth = previewHeight / aspect;
        }
        ImGui::Image(texture->GetResourceView().Get(), ImVec2(previewWidth, previewHeight));
        break;
    }
    case ResourceType::Model:
    {
        auto model = std::dynamic_pointer_cast<Model>(m_selectedResource);
        if (!model)
        {
            break;
        }
        ImGui::SeparatorText("Model");
        if (auto thumbnail = ThumbnailManager::GetThumbnail(model.get()))
        {
            ImGui::Image(thumbnail->GetSRV(), ImVec2(128.0f, 128.0f));
        }
        const Math::Vector3 size = model->GetBoundingBoxMax() - model->GetBoundingBoxMin();
        if (ImGui::BeginTable("##ModelInfo", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            InfoRow("Meshes", std::to_string(CountSubMeshes(model->m_root)));
            char sizeText[96];
            snprintf(sizeText, sizeof(sizeText), "%.2f x %.2f x %.2f", size.x, size.y, size.z);
            InfoRow("Bounds", sizeText);
            ImGui::EndTable();
        }

        ImGui::SeparatorText("Materials");
        auto& materials = model->GetMaterials();
        for (size_t i = 0; i < materials.size(); i++)
        {
            ImGui::PushID(static_cast<int>(i));
            ImGui::BeginGroup();
            const auto& material = materials[i];
            if (material)
            {
                if (auto thumbnail = ThumbnailManager::GetThumbnail(material.get()))
                {
                    ImGui::Image(thumbnail->GetSRV(), ImVec2(40.0f, 40.0f));
                    ImGui::SameLine();
                }
            }
            ImGui::BeginGroup();
            ImGui::TextDisabled("Slot %d", static_cast<int>(i));
            ImGui::TextUnformatted(material ? material->GetFilename().c_str() : "None");
            ImGui::EndGroup();
            ImGui::EndGroup();

            std::shared_ptr<DefaultMaterial> droppedMaterial;
            if (GetDropResource(droppedMaterial))
            {
                AddUndoAction(std::make_shared<UndoModelMaterials>(model, materials));
                materials[i] = droppedMaterial;
                model->SetUnsaved();
                ThumbnailManager::RegenerateThumbnail(model.get());
            }
            ImGui::PopID();
        }
        ImGui::TextDisabled("Drag a material from the asset browser onto a slot");
        break;
    }
    case ResourceType::Material:
    {
        if (auto material = std::dynamic_pointer_cast<DefaultMaterial>(m_selectedResource))
        {
            ImGui::SeparatorText("Material");
            MaterialEditor::RenderGUI(material);
        }
        break;
    }
    case ResourceType::Shader:
    {
        if (auto shader = std::dynamic_pointer_cast<Shader>(m_selectedResource))
        {
            ImGui::SeparatorText("Shader");
            MaterialEditor::ShaderInfo(shader);
            if (ImGui::Button("Recompile"))
            {
                shader->Compile();
            }
            ImGui::SameLine();
            if (ImGui::Button("Create Material"))
            {
                GetAssetBrowser()->CreateMaterialFromShader(path.parent_path(), shader);
            }
            ImGui::TextDisabled("Saving the file recompiles it, materials using it update right away");
        }
        break;
    }
    case ResourceType::Animation:
    {
        auto clip = std::dynamic_pointer_cast<AnimationClip>(m_selectedResource);
        if (!clip)
        {
            break;
        }
        ImGui::SeparatorText("Animation");
        if (ImGui::BeginTable("##AnimationInfo", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            char lengthText[32];
            snprintf(lengthText, sizeof(lengthText), "%.2f s", clip->GetDuration());
            InfoRow("Length", lengthText);
            InfoRow("Channels", std::to_string(clip->GetChannels().size()));
            ImGui::EndTable();
        }
        // Saved with the Save button above or when the scene is saved
        float speed = clip->GetSpeed();
        ImGui::PushItemWidth(104);
        if (ImGui::DragFloat("Speed", &speed, 0.01f, -10.0f, 10.0f))
        {
            clip->SetSpeed(speed);
            clip->SetUnsaved();
        }
        ImGui::PopItemWidth();
        bool looping = clip->IsLooping();
        if (ImGui::Checkbox("Looping", &looping))
        {
            clip->SetLooping(looping);
            clip->SetUnsaved();
        }
        ImGui::TextDisabled("Clips that don't loop hold their last pose, Play() starts them again");
        break;
    }
    case ResourceType::Audio:
    {
        if (!m_selectedResource)
        {
            m_selectedResource = ResourceManager::GetInstance()->GetResource<AudioSource>(path, true);
        }
        auto audio = std::dynamic_pointer_cast<AudioSource>(m_selectedResource);
        if (!audio)
        {
            break;
        }
        auto& audioFile = audio->GetAudioFile();
        ImGui::SeparatorText("Audio");
        if (ImGui::BeginTable("##AudioInfo", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            char lengthText[32];
            snprintf(lengthText, sizeof(lengthText), "%.2f s", audioFile.getLengthInSeconds());
            InfoRow("Length", lengthText);
            InfoRow("Sample rate", std::to_string(audioFile.getSampleRate()) + " Hz");
            InfoRow("Channels", audioFile.getNumChannels() == 1 ? "Mono" : std::to_string(audioFile.getNumChannels()));
            InfoRow("Bit depth", std::to_string(audioFile.getBitDepth()));
            ImGui::EndTable();
        }
        break;
    }
    case ResourceType::Script:
    {
        // Reload the preview when the file is saved from the external editor
        const auto writeTime = std::filesystem::last_write_time(path, error);
        if (!error && (m_selectedAssetText.empty() || writeTime != m_selectedAssetTextTime))
        {
            std::ifstream file(path);
            std::stringstream buffer;
            buffer << file.rdbuf();
            m_selectedAssetText = buffer.str();
            m_selectedAssetTextTime = writeTime;
        }
        const int lineCount = static_cast<int>(std::count(m_selectedAssetText.begin(), m_selectedAssetText.end(), '\n')) + 1;
        ImGui::SeparatorText("Script");
        ImGui::TextDisabled("%d lines, double click the file to edit it", lineCount);
        ImGui::InputTextMultiline("##ScriptPreview", m_selectedAssetText.data(), m_selectedAssetText.size() + 1, ImVec2(-FLT_MIN, -FLT_MIN), ImGuiInputTextFlags_ReadOnly);
        break;
    }
    case ResourceType::Scene:
    {
        ImGui::SeparatorText("Scene");
        if (path.stem().string() == IOManager::CurrentSceneName)
        {
            ImGui::TextDisabled("This is the scene that is open");
        }
        else
        {
            ImGui::TextDisabled("Double click or press Open Scene to load it, you will be asked to save first");
        }
        break;
    }
    case ResourceType::Prefab:
    {
        if (auto prefab = std::dynamic_pointer_cast<Prefab>(m_selectedResource))
        {
            ImGui::SeparatorText("Prefab");
            if (auto root = prefab->GetPrefabRoot())
            {
                std::function<int(GameObject*)> countObjects = [&](GameObject* gameObject)
                {
                    int count = 1;
                    for (auto* child : gameObject->GetChildren())
                    {
                        count += countObjects(child);
                    }
                    return count;
                };
                ImGui::TextDisabled("%d object(s), %d component(s) on the root", countObjects(root), static_cast<int>(root->GetComponents().size()));
            }
            ImGui::BeginDisabled(m_started);
            if (ImGui::Button("Place in Scene"))
            {
                if (auto instance = PrefabEditor::Instantiate(prefab, GetPositionInFontOfCamera(10.0f)))
                {
                    m_objectSelector.SetSelectedGameObject(instance);
                }
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("Tip: double click a prefab in the asset browser to edit it");
        }
        break;
    }
    default:
        break;
    }
}

void Editor::TopMenu()
{

    if (ImGui::BeginMainMenuBar())
    {
        if (IsStarted())
        {
            ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
        }
        if (ImGui::BeginMenu("File"))
        {
            if (ImGui::MenuItem("New Scene"))
            {
                m_pendingNewScene = true;
            }
            if (ImGui::MenuItem("Save", "Ctrl+S"))
            {
                SaveScene();
            }
            // Loading destroys every object, so it goes through OpenScene at the start of the next frame
            if (ImGui::MenuItem("Reload Scene"))
            {
                m_pendingScene = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder / (IOManager::CurrentSceneName + ".json");
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Build Game..."))
            {
                m_gameBuilder.Open();
            }
            ImGui::SetItemTooltip("Makes a folder with an exe that runs the game without the editor");
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Create"))
        {
            CreateObjectMenuItems(true);
            ImGui::Separator();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View"))
        {
            auto& physics = PhysicsVisualizer::GetSettings();
            ImGui::MenuItem("Physics Shapes", "Ctrl+Shift+P", &physics.Enabled);
            ImGui::SetItemTooltip("Wireframes of the collision shapes. While playing: the physics scene (static green, dynamic orange,\n"
                "asleep blue, kinematic purple, triggers yellow, hitboxes cyan). Otherwise: what the mesh components will collide with");
            if (ImGui::BeginMenu("Physics Shape Settings", physics.Enabled))
            {
                ImGui::SetNextItemWidth(140.0f);
                ImGui::SliderFloat("Distance", &physics.MaxDistance, 5.0f, 500.0f, "%.0f m");
                int maxLines = static_cast<int>(physics.MaxLines / 1000);
                ImGui::SetNextItemWidth(140.0f);
                if (ImGui::SliderInt("Line Budget", &maxLines, 10, 2000, "%dk"))
                {
                    physics.MaxLines = static_cast<size_t>(maxLines) * 1000;
                }
                ImGui::Checkbox("Static Shapes", &physics.Statics);
                ImGui::Checkbox("Hide Flat Inner Edges", &physics.HideCoplanarEdges);
                ImGui::TextDisabled("%zu lines, %zu shapes over budget", PhysicsVisualizer::GetLastLineCount(), PhysicsVisualizer::GetLastSkippedCount());
                ImGui::EndMenu();
            }

            if (ImGui::MenuItem("Navmesh render", "", NavigationManager::GetInstance()->IsDebugRendering()))
            {
                NavigationManager::GetInstance()->EnableDebugRender(!NavigationManager::GetInstance()->IsDebugRendering());
            }

            ImGui::Separator();
            ImGui::MenuItem("Profiler", "F3", m_profilerWindow.OpenFlag());
            ImGui::SetItemTooltip("Where the frame time goes: GPU time per render pass, CPU time per frame stage, draws and triangles");
            if (ImGui::MenuItem("VSync", nullptr, &GpuProfiler::VSync))
            {
                // Saved with the layout (GuiManager's imgui.ini handler)
                ImGui::MarkIniSettingsDirty();
            }
            ImGui::SetItemTooltip("Wait for the screen's refresh before showing a frame. Off shows every frame as soon as it\n"
                "is done (higher FPS, may tear)");

            ImGui::Separator();
            if (ImGui::MenuItem("Frame Selection", "F", false, m_objectSelector.SelectedGameObject() != nullptr))
            {
                FocusSelection();
            }
            ImGui::MenuItem("ImGui Demo", nullptr, &m_showImGuiDemo);
            ImGui::Separator();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Tools"))
        {
            if (ImGui::MenuItem("Level Builder", "Ctrl+B", m_levelBuilder.IsActive()))
            {
                SetLevelBuilderActive(!m_levelBuilder.IsActive());
            }
            if (ImGui::MenuItem("Place Reflection Probes"))
            {
                PlaceReflectionProbes();
            }
            ImGui::SetItemTooltip("Puts a reflection probe in every room, corridor and open area of the static geometry\n"
                "(inside the GI volume's box if there is one) and replaces the probes placed last time.\n"
                "Probes you placed yourself stay, and so do placed ones marked \"Keep When Placing Again\"");
            ImGui::Separator();
            if (ImGui::MenuItem("Translate", "W", m_currentGizmoOperation == ImGuizmo::TRANSLATE))
            {
                m_currentGizmoOperation = ImGuizmo::TRANSLATE;
            }
            if (ImGui::MenuItem("Rotate", "E", m_currentGizmoOperation == ImGuizmo::ROTATE))
            {
                m_currentGizmoOperation = ImGuizmo::ROTATE;
            }
            if (ImGui::MenuItem("Scale", "R", m_currentGizmoOperation == ImGuizmo::SCALE))
            {
                m_currentGizmoOperation = ImGuizmo::SCALE;
            }

            ImGui::SliderFloat("Camera Speed", &m_editorCameraController.m_speed, 1.0f, 400.0f);

            ImGui::Separator();
            if (ImGui::MenuItem("World", "", m_currentGizmoMode == ImGuizmo::WORLD))
            {
                m_currentGizmoMode = ImGuizmo::WORLD;
            }
            if (ImGui::MenuItem("Local", "", m_currentGizmoMode == ImGuizmo::LOCAL))
            {
                m_currentGizmoMode = ImGuizmo::LOCAL;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Snap", "", m_useSnap == true))
            {
                m_useSnap = !m_useSnap;
            }
            ImGui::Separator();
            
            // View modes, picking the active one again goes back to lit
            const auto viewMode = [](const char* label, PbrRender::RenderMode mode, const char* tooltip)
            {
                PbrRender::RenderMode& current = RenderManager::GetInstance()->GetPbrRenderer()->m_renderMode;
                if (ImGui::MenuItem(label, "", current == mode))
                {
                    current = current == mode ? PbrRender::RENDER_MODE_DEFAULT : mode;
                }
                ImGui::SetItemTooltip("%s", tooltip);
            };
            viewMode("Unlit", PbrRender::RENDER_MODE_UNLIT, "Textures only, no lighting");
            viewMode("Lighting Only", PbrRender::RENDER_MODE_LIGHTING, "Every surface grey, shows the light and shadows alone");
            viewMode("Indirect Light", PbrRender::RENDER_MODE_INDIRECT, "Only the bounced and sky light (GI volume, reflection probes, sky) on white surfaces.\nLight leaking through walls shows up here");
            ImGui::EndMenu();
        }
        if (IsStarted())
        {
            ImGui::PopItemFlag();
            ImGui::PopStyleVar();
        }

        static int lastFps[5]{};

        int currentFps = static_cast<int>(1.0f / TimeManager::GetDeltaTime());

        for (int i = 4; i > 0; --i) {
            lastFps[i] = lastFps[i - 1];
        }
        lastFps[0] = currentFps;

        int fpsSum = 0;
        for (int i = 0; i < 5; ++i) {
            fpsSum += lastFps[i];
        }
        int averageFps = fpsSum / 5;

        // Play controls centred in the menu bar (never over the menus), slightly inset from its edges
        const float barHeight = ImGui::GetFrameHeight();
        const float inset = 2.0f;
        const ImVec2 playSize(barHeight * 2.4f, barHeight - inset * 2.0f);
        const ImVec2 toggleSize(barHeight * 1.4f, barHeight - inset * 2.0f);
        const float groupSpacing = 4.0f;
        const float groupWidth = playSize.x + (groupSpacing + toggleSize.x) * 2.0f;
        const float menusEnd = ImGui::GetCursorPosX() + ImGui::GetStyle().ItemSpacing.x;
        const float barY = ImGui::GetCursorPosY();

        const auto coloredButton = [&](const char* label, const ImVec2& size, const ImVec4& color)
        {
            ImGui::SetCursorPosY(barY + inset);
            ImGui::PushStyleColor(ImGuiCol_Button, color);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(color.x * 1.25f, color.y * 1.25f, color.z * 1.25f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(color.x * 0.8f, color.y * 0.8f, color.z * 0.8f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            const bool pressed = ImGui::Button(label, size);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(4);
            return pressed;
        };

        ImGui::SetCursorPosX(std::max(menusEnd, (ImGui::GetWindowWidth() - groupWidth) * 0.5f));
        if (!m_started)
        {
            if (coloredButton("\xef\x81\x8b##Play", playSize, ImVec4(0.18f, 0.50f, 0.24f, 1.0f))) // ICON_FA_PLAY
            {
                StartSimulation();
            }
            ImGui::SetItemTooltip("Play");
        }
        // Escape also stops while the game's input is off (playing in the viewport panel, another panel has focus)
        else
        {
            const bool stopPressed = coloredButton("\xef\x81\x8d##Stop", playSize, ImVec4(0.62f, 0.20f, 0.20f, 1.0f)); // ICON_FA_STOP
            ImGui::SetItemTooltip("Stop (Escape)");
            if (stopPressed || Input::GetKeyPressed(InputId::Escape) ||
                (!m_gameViewFocused && !m_gameFullscreen && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
            {
                StopSimulation();
            }
        }

        ImGui::SameLine(0.0f, groupSpacing);
        const ImVec4 toggleColor = m_gameFullscreen ? ImVec4(0.22f, 0.42f, 0.68f, 1.0f) : ImVec4(0.30f, 0.30f, 0.32f, 1.0f);
        if (coloredButton("\xef\x81\xa5##Fullscreen", toggleSize, toggleColor)) // ICON_FA_EXPAND
        {
            m_gameFullscreen = !m_gameFullscreen;
            if (m_started)
            {
                UpdateGameViewport();
            }
        }
        ImGui::SetItemTooltip("Play fullscreen: %s\n"
            "On: the game fills the window while it plays, Shift+F1 opens its scene in the second window to change it.\n"
            "Off: it plays in the viewport panel with the editor's panels around it. Click the game to play,\n"
            "Shift+F1 gives the mouse back to the editor", m_gameFullscreen ? "on" : "off");

        ImGui::SameLine(0.0f, groupSpacing);
        ImGui::BeginDisabled(m_started);
        if (coloredButton("\xef\x9b\xa3##BuildGame", toggleSize, ImVec4(0.30f, 0.30f, 0.32f, 1.0f))) // ICON_FA_HAMMER
        {
            m_gameBuilder.Open();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Build Game: a folder with an exe that runs the game without the editor (also File > Build Game)");

        // FPS at the right end of the bar
        const std::string fpsText = "FPS: " + std::to_string(averageFps);
        ImGui::SameLine();
        ImGui::SetCursorPosY(barY);
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
            ImGui::GetWindowWidth() - ImGui::CalcTextSize(fpsText.c_str()).x - ImGui::GetStyle().ItemSpacing.x * 2.0f));
        ImGui::TextDisabled("%s", fpsText.c_str());
        ImGui::EndMainMenuBar();
    }
}



void Editor::CreateObjectMenuItems(bool allowPrefabs)
{
    auto CreateMeshObject = [&](const std::string& gameObjectName, const std::string& meshName)
    {
        auto gameObject = ObjectManager::GetInstance()->CreateObject(gameObjectName);
        AddUndoAction(std::make_shared<UndoCreateGameObject>(gameObject));
        PlaceInCurrentGroup(gameObject);
        gameObject->SetPosition(GetPositionInFontOfCamera(10.0f));
        m_objectSelector.SetSelectedGameObject(gameObject);
        auto meshComponent = ComponentFactory::CreateComponent(gameObject, Component::Type::Mesh);
        std::static_pointer_cast<MeshComponent>(meshComponent)->SetMesh(ResourceManager::GetInstance()->GetResource<Model>(meshName));

        gameObject->AddComponent(meshComponent);
    };

    if (ImGui::MenuItem("Cube", ""))
    {
        CreateMeshObject("Cube", "Default Cube");
    }
    if (ImGui::MenuItem("Plane", ""))
    {
        CreateMeshObject("Plane", "Default Plane");
    }
    if (ImGui::MenuItem("Sphere", ""))
    {
        CreateMeshObject("Sphere", "Default Sphere");
    }
    if (ImGui::MenuItem("Cylinder", ""))
    {
        CreateMeshObject("Cylinder", "Default Cylinder");
    }
    if (ImGui::MenuItem("Terrain", ""))
    {
        auto gameObject = ObjectManager::GetInstance()->CreateObject("Terrain");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(gameObject));
        PlaceInCurrentGroup(gameObject);
        gameObject->SetPosition(GetPositionInFontOfCamera(100.0f));
        m_objectSelector.SetSelectedGameObject(gameObject);
        auto terrainComponent = ComponentFactory::CreateComponent(gameObject, Component::Type::Terrain);
        gameObject->AddComponent(terrainComponent);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Group", "") && !IsStructureLocked())
    {
        // A folder of the hierarchy, new objects go into it until another group is picked
        CreateGroup(GetCurrentGroup(), false);
    }
    if (ImGui::MenuItem("Empty GameObject", ""))
    {
        auto newGameObject = ObjectManager::GetInstance()->CreateObject("new GameObject");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(newGameObject));
        PlaceInCurrentGroup(newGameObject);
        newGameObject->SetPosition(GetPositionInFontOfCamera(10.0f));
        m_objectSelector.SetSelectedGameObject(newGameObject);
    }            
    if (ImGui::MenuItem("Point Light", ""))
    {
        auto newGameObject = ObjectManager::GetInstance()->CreateObject("new Point Light");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(newGameObject));
        PlaceInCurrentGroup(newGameObject);
        newGameObject->SetPosition(GetPositionInFontOfCamera(10.0f));
        newGameObject->AddComponent(ComponentFactory::CreateComponent(newGameObject,Component::Type::Light));
        m_objectSelector.SetSelectedGameObject(newGameObject);
    }
    if (ImGui::MenuItem("Spot Light", ""))
    {
        auto newGameObject = ObjectManager::GetInstance()->CreateObject("new Spot Light");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(newGameObject));
        PlaceInCurrentGroup(newGameObject);
        // Pointing straight down is the most common use
        newGameObject->SetWorldMatrix(Math::Matrix::MakeRotationX(Math::HalfPI));
        newGameObject->SetPosition(GetPositionInFontOfCamera(10.0f));
        auto lightComponent = std::static_pointer_cast<LightComponent>(ComponentFactory::CreateComponent(newGameObject, Component::Type::Light));
        lightComponent->GetLight()->Type = Light::LightType::Spot;
        newGameObject->AddComponent(lightComponent);
        m_objectSelector.SetSelectedGameObject(newGameObject);
    }
    if (ImGui::MenuItem("GI Volume", ""))
    {
        auto newGameObject = ObjectManager::GetInstance()->CreateObject("GI Volume");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(newGameObject));
        PlaceInCurrentGroup(newGameObject);
        newGameObject->SetPosition(GetPositionInFontOfCamera(10.0f));
        newGameObject->AddComponent(ComponentFactory::CreateComponent(newGameObject, Component::Type::GIVolume));
        m_objectSelector.SetSelectedGameObject(newGameObject);
    }
    if (ImGui::MenuItem("Navigation Bounds", ""))
    {
        auto newGameObject = ObjectManager::GetInstance()->CreateObject("Navigation Bounds");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(newGameObject));
        PlaceInCurrentGroup(newGameObject);
        newGameObject->SetPosition(GetPositionInFontOfCamera(10.0f));
        newGameObject->AddComponent(ComponentFactory::CreateComponent(newGameObject, Component::Type::NavMeshBounds));
        m_objectSelector.SetSelectedGameObject(newGameObject);
    }
    if (ImGui::MenuItem("Reflection Probe", ""))
    {
        auto newGameObject = ObjectManager::GetInstance()->CreateObject("new Reflection Probe");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(newGameObject));
        PlaceInCurrentGroup(newGameObject);
        newGameObject->SetPosition(GetPositionInFontOfCamera(5.0f));
        newGameObject->AddComponent(ComponentFactory::CreateComponent(newGameObject, Component::Type::ReflectionProbe));
        m_objectSelector.SetSelectedGameObject(newGameObject);
    }
    if (ImGui::MenuItem("Effect", ""))
    {
        auto newGameObject = ObjectManager::GetInstance()->CreateObject("new Effect");
        AddUndoAction(std::make_shared<UndoCreateGameObject>(newGameObject));
        PlaceInCurrentGroup(newGameObject);
        newGameObject->SetPosition(GetPositionInFontOfCamera(5.0f));
        newGameObject->AddComponent(ComponentFactory::CreateComponent(newGameObject, Component::Type::Particle));
        m_objectSelector.SetSelectedGameObject(newGameObject);
    }
    // A prefab can not hold instances of other prefabs
    if (!allowPrefabs)
    {
        return;
    }
    // A submenu with a filter and a scrolling list: every prefab in the main menu made it taller than the window, ImGui
    // pushed it up over the menu bar and releasing the click on "Create" created the item under the mouse
    ImGui::Separator();
    if (ImGui::BeginMenu("Prefabs"))
    {
        std::vector<std::pair<std::string, std::shared_ptr<Prefab>>> entries;
        for (auto& prefab : ResourceManager::GetInstance()->GetResources<Prefab>())
        {
            auto prefabObject = prefab ? prefab->GetPrefabRoot() : nullptr;
            if (prefabObject != nullptr)
            {
                entries.emplace_back(prefabObject->GetName(), prefab);
            }
        }
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

        static ImGuiTextFilter filter;
        if (ImGui::IsWindowAppearing())
        {
            filter.Clear();
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::InputTextWithHint("##PrefabFilter", "Search", filter.InputBuf, IM_ARRAYSIZE(filter.InputBuf)))
        {
            filter.Build();
        }
        entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto& entry) { return !filter.PassFilter(entry.first.c_str()); }), entries.end());
        if (entries.empty())
        {
            ImGui::TextDisabled("No prefabs found");
        }
        const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
        const float listHeight = std::min(static_cast<float>(entries.size()) * rowHeight + ImGui::GetStyle().WindowPadding.y, rowHeight * 20.0f);
        if (!entries.empty() && ImGui::BeginChild("##PrefabList", ImVec2(220.0f, listHeight), ImGuiChildFlags_NavFlattened))
        {
            for (auto& [name, prefab] : entries)
            {
                ImGui::PushID(prefab.get());
                if (ImGui::MenuItem(name.c_str(), ""))
                {
                    if (auto instance = PrefabEditor::Instantiate(prefab, GetPositionInFontOfCamera(10.0f)))
                    {
                        m_objectSelector.SetSelectedGameObject(instance);
                    }
                }
                ImGui::PopID();
            }
        }
        if (!entries.empty())
        {
            ImGui::EndChild();
        }
        ImGui::EndMenu();
    }
}

void Editor::GameObjectComponentWindow()
{
    ImGui::PushStyleColor(ImGuiCol_FrameBg,ImVec4(0,0,0,1));

    if (ImGui::BeginListBox("##GOCW", ImGui::GetContentRegionAvail()))
    {
        if (m_started && !m_editingPrefab)
        {
            PlayEditBar(m_objectSelector.SelectedGameObject());
        }
        else if (m_editingPrefab)
        {
            const auto prefab = m_prefabEditor.GetEditedPrefab();
            ImGui::TextColored(ImVec4(0.45f, 0.75f, 1.0f, 1.0f), "Editing prefab %s", prefab ? prefab->GetFilename().c_str() : "");
            CreatePrefabButton(m_objectSelector.SelectedGameObject());
        }
        else if (GameObject* instanceRoot = m_objectSelector.SelectedGameObject()->GetPrefabInstanceRoot())
        {
            auto prefab = instanceRoot->GetPrefab();
            ImGui::TextColored(ImVec4(0.45f, 0.75f, 1.0f, 1.0f), "\xef\x86\xb3  Prefab instance of %s", prefab->GetFilename().c_str()); // ICON_FA_CUBES
            ImGui::TextDisabled("Read only here, edit the prefab to change every instance");
            if (ImGui::Button("Edit Prefab"))
            {
                m_prefabEditor.Open(prefab);
            }
            if (m_objectSelector.SelectedGameObject() != instanceRoot)
            {
                ImGui::SameLine();
                if (ImGui::Button("Select Instance"))
                {
                    m_objectSelector.SetSelectedGameObject(instanceRoot);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Unpack"))
            {
                AddUndoAction(std::make_shared<UndoUnpackPrefab>(instanceRoot->GetId(), prefab));
                instanceRoot->SetPrefab(nullptr);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Turn this instance into ordinary objects that can be edited here.\nThey are no longer updated when the prefab changes.");
            }
            CreatePrefabButton(m_objectSelector.SelectedGameObject());
        }
        else
        {
            if (m_objectSelector.SelectedGameObject()->IsPartOfPrefabHierarchy() || 
                m_objectSelector.SelectedGameObject()->GetComponentOfType<TerrainComponent>() != nullptr)
            {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button("Convert to prefab"))
            {
                std::string filename = m_objectSelector.SelectedGameObject()->GetName();
                filename.append(IOManager::GetResourceData<ResourceType::Prefab>().SpectralExtension);
                auto file = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Prefab>().Folder / filename;
                std::filesystem::create_directories(file.parent_path());
                const bool createdFile = !std::filesystem::exists(file);

                auto prefabJson = IOManager::SaveGameObject(m_objectSelector.SelectedGameObject());
                Json::Serialize(prefabJson, file);

                auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>(file);
                if (prefab)
                {
                    // An older prefab with the same name may already be loaded
                    prefab->Reload(file);
                    prefab->SetPath(file);
                    m_objectSelector.SelectedGameObject()->SetPrefab(prefab);
                    AddUndoAction(std::make_shared<UndoConvertToPrefab>(m_objectSelector.SelectedGameObject(), file, createdFile));
                    ThumbnailManager::RegenerateThumbnail(prefab.get());
                    m_assetBrowser.RefreshFolder();
                }
            }

            if (m_objectSelector.SelectedGameObject()->IsPartOfPrefabHierarchy())
            {
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    ImGui::SetTooltip("This gameobject is part of a prefab hierarchy.");
                }
                ImGui::EndDisabled();

            }
            if (m_objectSelector.SelectedGameObject()->GetComponentOfType<TerrainComponent>() != nullptr)
            {
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                {
                    ImGui::SetTooltip("Terrain cannot be part of a prefab.");
                }
                ImGui::EndDisabled();

            }
        }

        auto width = ImGui::GetWindowWidth() - 30;

        // The selection can change above (edit or unpack the prefab)
        GameObject* selected = m_objectSelector.SelectedGameObject();
        const bool locked = IsPrefabLocked(selected);

        // Children of skeletal meshes can follow one of the parent's bones
        GameObject* parent = selected->GetParent();
        auto parentMesh = parent ? parent->GetComponentOfType<MeshComponent>() : nullptr;
        if (parentMesh && parentMesh->GetMesh() && parentMesh->GetMesh()->HasSkeleton())
        {
            ImGui::PopStyleColor();
            ImGui::BeginDisabled(IsTransformLocked(selected) || IsStructureLocked());
            const std::string currentBone = selected->GetParentBone();
            if (ImGui::BeginCombo("Parent Bone", currentBone.empty() ? "None" : currentBone.c_str()))
            {
                if (ImGui::Selectable("None", currentBone.empty()) && !currentBone.empty())
                {
                    AddUndoAction(std::make_shared<UndoSetParent>(selected, parent));
                    selected->SetParentBone("");
                }
                for (const auto& node : parentMesh->GetMesh()->m_skeleton.Nodes)
                {
                    if (ImGui::Selectable(node.Name.c_str(), node.Name == currentBone) && node.Name != currentBone)
                    {
                        AddUndoAction(std::make_shared<UndoSetParent>(selected, parent));
                        selected->SetParentBone(node.Name);
                    }
                }
                ImGui::EndCombo();
            }
            if (!currentBone.empty() && ImGui::Button("Snap To Bone"))
            {
                AddUndoAction(std::make_shared<UndoTransform>(std::vector<std::pair<GameObject*, Math::Matrix>>{ { selected, selected->GetWorldMatrix() } }));
                selected->SetLocalMatrix(Math::Matrix());
                selected->SyncPhysicsActors();
            }
            ImGui::EndDisabled();
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 1));
        }

        auto components = selected->GetComponents();
        for (auto it = components.begin(); it != components.end();)
        {
            ImGui::PopStyleColor();
            bool close = true;
            ImGui::PushID(it->get());
            // Locked components can still be expanded to look at them, but not changed or removed
            if (ImGui::CollapsingHeader(it->get()->GetComponentName().c_str(), locked ? nullptr : &close, ImGuiTreeNodeFlags_None | ImGuiTreeNodeFlags_DefaultOpen))
            {
                ImGui::BeginDisabled(locked);
                Component* component = it->get();
                const std::string previousState = UndoComponent::SaveState(component);
                // The material slots belong to the model asset, not the component
                auto meshComponent = dynamic_cast<MeshComponent*>(component);
                auto model = meshComponent ? meshComponent->GetMesh() : nullptr;
                const auto previousMaterials = model ? model->GetMaterials() : std::vector<std::shared_ptr<DefaultMaterial>>{};

                component->ComponentEditor();

                if (!previousState.empty() && UndoComponent::SaveState(component) != previousState)
                {
                    RecordEdit(component, [&]() { return UndoComponent::Changed(selected, component, previousState); });
                    MarkPlayEdit(selected);
                }
                if (model && model->GetMaterials() != previousMaterials)
                {
                    RecordEdit(model.get(), [&]() { return std::make_shared<UndoModelMaterials>(model, previousMaterials); });
                }
                ImGui::EndDisabled();
            }
            if (!close)
            {
                MarkPlayEdit(selected);
                AddUndoAction(UndoComponent::Removed(selected, *it));
                selected->RemoveComponent(*it);
            }
            else
            {
                it++;
            }
            ImGui::PopID();
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 1));
        }
        if (!locked && ImGui::Button("Add Component##02", ImVec2(ImGui::GetContentRegionAvail().x, 40)))
        {
            MarkPlayEdit(selected);
            PropertyWindowFactory::SelectComponent(selected);
        }
        ImGui::EndListBox();
    }

    ImGui::PopStyleColor();
}

bool Editor::CanCreatePrefabFrom(GameObject* gameObject) const
{
    if (gameObject == nullptr || gameObject->GetComponentOfType<TerrainComponent>() != nullptr)
    {
        return false;
    }
    if (m_editingPrefab)
    {
        // The prefab's root is the prefab already
        return !m_prefabEditor.IsRoot(gameObject);
    }
    // A part of an instance in the scene, not while playing (it would save the game's state). Ordinary objects use
    // "Convert to prefab", which also links them
    GameObject* instanceRoot = gameObject->GetPrefabInstanceRoot();
    return !m_started && instanceRoot != nullptr && instanceRoot != gameObject;
}

void Editor::CreatePrefabFrom(GameObject* gameObject)
{
    if (!CanCreatePrefabFrom(gameObject))
    {
        return;
    }
    auto prefab = PrefabEditor::CreatePrefabFromObject(gameObject);
    if (!prefab)
    {
        return;
    }
    // Undo removes the new file, unless it was edited since
    auto undo = std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{});
    undo->AddCreatedFile(PrefabEditor::GetPrefabPath(prefab));
    AddUndoAction(undo);
    m_assetBrowser.RefreshFolder();
}

void Editor::CreatePrefabButton(GameObject* selected)
{
    if (!CanCreatePrefabFrom(selected))
    {
        return;
    }
    if (ImGui::Button("Create Prefab From Object"))
    {
        CreatePrefabFrom(selected);
    }
    ImGui::SetItemTooltip("Saves a copy of %s and its children as a new prefab in Prefabs/.\n"
        "The prefab it is in doesn't change, the object stays a part of it.", selected->GetName().c_str());
}

bool Editor::IsPrefabLocked(GameObject* gameObject) const
{
    // While playing every object can be tried out, the changes are undone when the game stops
    if (m_started && !m_editingPrefab)
    {
        return false;
    }
    return gameObject != nullptr && gameObject->GetPrefabInstanceRoot() != nullptr;
}

bool Editor::IsTransformLocked(GameObject* gameObject) const
{
    if (m_started && !m_editingPrefab)
    {
        return false;
    }
    GameObject* instanceRoot = gameObject ? gameObject->GetPrefabInstanceRoot() : nullptr;
    return instanceRoot != nullptr && instanceRoot != gameObject;
}

void Editor::StopSimulation()
{
    if (!m_started)
    {
        return;
    }
    m_started = false;
    m_objectSelector.SetSelectedGameObject(nullptr);
    // The scene resets at the start of the next frame, the hand made edits are undone after it
    m_playRevertPending = true;
    // The viewport panel's targets are made again for its size
    m_viewportTargetSize = ImVec2(0.0f, 0.0f);
}

void Editor::StartSimulation()
{
    if (m_started)
    {
        return;
    }
    // A built game never goes back to edit mode, nothing to restore
    if (!m_gameMode)
    {
        BeginPlayEdits();
    }
    m_started = true;
    UpdateGameViewport();
}

void Editor::StartGameMode(const std::string& title)
{
    m_gameMode = true;
    m_gameFullscreen = true;
    // The editor's layout file is no business of the game's (and would be written next to the player's exe)
    if (ImGui::GetCurrentContext())
    {
        ImGui::GetIO().IniFilename = nullptr;
    }
    Render::SetWindowTitle(title);
    StartSimulation();
}

void Editor::UpdateGameViewport()
{
    // In the panel the game takes the mouse and keys right away
    m_focusGameView = !m_gameFullscreen;
    if (m_gameFullscreen)
    {
        const ImVec2 windowPosition = ImGui::GetCurrentContext() ? ImGui::GetMainViewport()->Pos : ImVec2(0.0f, 0.0f);
        RenderManager::GetInstance()->OnViewportResize(Math::Vector2(windowPosition.x, windowPosition.y), Render::GetWindowSizef());
    }
    // The viewport panel makes its targets again for its size
    m_viewportTargetSize = ImVec2(0.0f, 0.0f);
}

void Editor::MarkPlayEdit(GameObject* gameObject)
{
    if (m_started && !m_editingPrefab && gameObject)
    {
        m_playEditedObjects.insert(gameObject->GetId());
    }
}

void Editor::BeginPlayEdits()
{
    // Edits made while playing are undone one by one with their own stack, the edit mode's waits
    CommitPendingEdits();
    m_pendingEdits.clear();
    m_editUndoStack.clear();
    std::swap(m_editUndoStack, m_undoStack);

    m_playSnapshot.clear();
    m_playEditedObjects.clear();
    m_playKept.clear();
    for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
    {
        PlaySnapshot& snapshot = m_playSnapshot[gameObject->GetId()];
        snapshot.Name = gameObject->GetName();
        for (const auto& component : gameObject->GetComponents())
        {
            snapshot.Components.emplace_back(component, UndoComponent::SaveState(component.get()));
        }
    }
    m_playLighting = std::make_unique<PlayLightingSnapshot>();
    m_playLighting->Settings = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
}

void Editor::RevertPlayEdits()
{
    ObjectManager* objectManager = ObjectManager::GetMainInstance();
    std::unordered_map<unsigned long long, GameObject*> objects;
    for (const auto& gameObject : objectManager->GetGameObjects())
    {
        objects[gameObject->GetId()] = gameObject.get();
    }
    int reverted = 0;
    for (unsigned long long id : m_playEditedObjects)
    {
        auto object = objects.find(id);
        auto snapshot = m_playSnapshot.find(id);
        // Objects spawned while playing are gone after the reset
        if (object == objects.end() || snapshot == m_playSnapshot.end())
        {
            continue;
        }
        GameObject* owner = object->second;
        owner->SetName(snapshot->second.Name);
        const auto& saved = snapshot->second.Components;
        auto& components = owner->GetComponents();
        const auto wasSaved = [&](const std::shared_ptr<Component>& component)
        {
            return std::any_of(saved.begin(), saved.end(), [&](const auto& entry) { return entry.first == component; });
        };

        // Components added while playing go, removed ones come back where they were
        const std::vector<std::shared_ptr<Component>> current = components;
        for (const auto& component : current)
        {
            if (!wasSaved(component))
            {
                objectManager->UnregisterComponent(component);
                component->OnActiveChanged(false);
                owner->RemoveComponent(component);
            }
        }
        for (size_t i = 0; i < saved.size(); i++)
        {
            const auto& component = saved[i].first;
            if (std::find(components.begin(), components.end(), component) == components.end())
            {
                components.insert(components.begin() + std::min(i, components.size()), component);
                objectManager->RegisterComponent(component);
                if (owner->IsActive())
                {
                    component->OnActiveChanged(true);
                }
            }
        }
        // Edited values: rebuilt from the saved state like an undo
        for (const auto& [component, state] : saved)
        {
            if (!state.empty() && UndoComponent::SaveState(component.get()) != state)
            {
                UndoComponent::Changed(owner, component.get(), state)->Execute();
            }
        }
        reverted++;
    }
    if (m_playLighting)
    {
        SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings() = m_playLighting->Settings;
    }
    if (reverted > 0)
    {
        Logger::Info("Undid the changes made while playing to {} object(s)", reverted);
    }

    m_playSnapshot.clear();
    m_playEditedObjects.clear();
    m_playLighting.reset();
    // Back to the edit mode's undo stack
    m_pendingEdits.clear();
    m_undoStack.clear();
    std::swap(m_undoStack, m_editUndoStack);
    SetPropertyWindow(nullptr);
    // The kept edits go on the undone scene, with an edit mode undo step
    ApplyKeptPlayEdits();
}

namespace
{
    GameObject* FindSceneObject(unsigned long long id)
    {
        for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
        {
            if (gameObject->GetId() == id)
            {
                return gameObject.get();
            }
        }
        return nullptr;
    }
}

std::vector<unsigned long long> Editor::GetPlayEditGroup(GameObject* gameObject) const
{
    std::vector<unsigned long long> ids;
    if (gameObject == nullptr)
    {
        return ids;
    }
    GameObject* instanceRoot = gameObject->GetPrefabInstanceRoot();
    if (instanceRoot == nullptr)
    {
        if (m_playEditedObjects.count(gameObject->GetId()) > 0)
        {
            ids.push_back(gameObject->GetId());
        }
        return ids;
    }
    // The prefab gets the changes of every part of the instance
    std::function<void(GameObject*)> visit = [&](GameObject* object)
    {
        if (m_playEditedObjects.count(object->GetId()) > 0)
        {
            ids.push_back(object->GetId());
        }
        for (GameObject* child : object->GetChildren())
        {
            visit(child);
        }
    };
    visit(instanceRoot);
    return ids;
}

Editor::KeptPlayEdit Editor::CapturePlayEdit(GameObject* gameObject) const
{
    KeptPlayEdit kept;
    kept.Name = gameObject->GetName();
    if (GameObject* instanceRoot = gameObject->GetPrefabInstanceRoot())
    {
        kept.PrefabAsset = instanceRoot->GetPrefab();
        for (GameObject* object = gameObject; object != instanceRoot; object = object->GetParent())
        {
            const auto siblings = object->GetParent()->GetChildren();
            const size_t index = std::find(siblings.begin(), siblings.end(), object) - siblings.begin();
            kept.Path.insert(kept.Path.begin(), { index, object->GetName() });
        }
    }
    const auto snapshot = m_playSnapshot.find(gameObject->GetId());
    for (const auto& component : gameObject->GetComponents())
    {
        KeptPlayEdit::Entry entry{ -1, component, static_cast<int>(component->GetComponentType()), UndoComponent::SaveState(component.get()) };
        if (snapshot != m_playSnapshot.end() && !kept.PrefabAsset)
        {
            const auto& saved = snapshot->second.Components;
            for (size_t i = 0; i < saved.size(); i++)
            {
                if (saved[i].first == component)
                {
                    entry.SnapshotIndex = static_cast<int>(i);
                }
            }
        }
        kept.Components.push_back(std::move(entry));
    }
    return kept;
}

bool Editor::IsKeptPlayEditCurrent(GameObject* gameObject, const KeptPlayEdit& kept) const
{
    const auto& components = gameObject->GetComponents();
    if (gameObject->GetName() != kept.Name || components.size() != kept.Components.size())
    {
        return false;
    }
    for (size_t i = 0; i < components.size(); i++)
    {
        if (components[i] != kept.Components[i].Object || UndoComponent::SaveState(components[i].get()) != kept.Components[i].State)
        {
            return false;
        }
    }
    return true;
}

Editor::PlayEditState Editor::GetPlayEditState(GameObject* gameObject) const
{
    const auto ids = GetPlayEditGroup(gameObject);
    if (ids.empty())
    {
        return PlayEditState::None;
    }
    for (unsigned long long id : ids)
    {
        auto kept = m_playKept.find(id);
        GameObject* object = FindSceneObject(id);
        if (kept == m_playKept.end() || object == nullptr || !IsKeptPlayEditCurrent(object, kept->second))
        {
            return PlayEditState::Changed;
        }
    }
    return PlayEditState::Kept;
}

void Editor::KeepPlayEdits(GameObject* gameObject)
{
    if (!m_started || gameObject == nullptr)
    {
        return;
    }
    for (unsigned long long id : GetPlayEditGroup(gameObject))
    {
        if (GameObject* object = FindSceneObject(id))
        {
            m_playKept[id] = CapturePlayEdit(object);
        }
    }
}

void Editor::KeepAllPlayEdits()
{
    if (!m_started)
    {
        return;
    }
    for (unsigned long long id : m_playEditedObjects)
    {
        if (GameObject* object = FindSceneObject(id))
        {
            m_playKept[id] = CapturePlayEdit(object);
        }
    }
}

void Editor::ForgetKeptPlayEdits(GameObject* gameObject)
{
    for (unsigned long long id : GetPlayEditGroup(gameObject))
    {
        m_playKept.erase(id);
    }
}

void Editor::ApplyKeptPlayEdit(GameObject* owner, const KeptPlayEdit& kept, std::vector<std::shared_ptr<Undo>>* undo)
{
    if (owner->GetName() != kept.Name)
    {
        if (undo)
        {
            undo->push_back(std::make_shared<UndoRename>(owner, owner->GetName()));
        }
        owner->SetName(kept.Name);
    }

    // A part of a prefab (a template object outside of the scene) gets every component again from the kept states
    if (kept.PrefabAsset)
    {
        auto& components = owner->GetComponents();
        std::vector<std::shared_ptr<Component>> unused = components;
        std::vector<std::shared_ptr<Component>> rebuilt;
        for (const auto& entry : kept.Components)
        {
            const auto type = static_cast<Component::Type>(entry.Type);
            if (entry.State.empty())
            {
                // Saves nothing (particles, terrain), the prefab's own one stays
                auto same = std::find_if(unused.begin(), unused.end(), [&](const auto& c) { return c->GetComponentType() == type; });
                if (same != unused.end())
                {
                    rebuilt.push_back(*same);
                    unused.erase(same);
                }
                else
                {
                    Logger::Warning("A {} component added while playing can't be written to prefab {}", entry.Object->GetComponentName(), kept.PrefabAsset->GetFilename());
                }
                continue;
            }
            rapidjson::Document document;
            if (document.Parse(entry.State.c_str()).HasParseError() || !document.IsObject())
            {
                continue;
            }
            if (auto component = ComponentFactory::CreateComponent(owner, type, nullptr, false))
            {
                component->LoadComponent(document);
                rebuilt.push_back(component);
            }
        }
        components = std::move(rebuilt);
        return;
    }

    ObjectManager* objectManager = ObjectManager::GetMainInstance();
    // The play edits were undone, so the components are the play start snapshot's again, in its order
    const std::vector<std::shared_ptr<Component>> before = owner->GetComponents();
    std::vector<bool> stays(before.size(), false);
    for (const auto& entry : kept.Components)
    {
        if (entry.SnapshotIndex >= 0 && entry.SnapshotIndex < static_cast<int>(before.size()))
        {
            stays[entry.SnapshotIndex] = true;
        }
    }
    // Removed while playing, the last first so undo puts each back at its index
    for (size_t i = before.size(); i-- > 0;)
    {
        if (!stays[i])
        {
            auto removed = UndoComponent::Removed(owner, before[i]);
            owner->RemoveComponent(before[i]);
            if (undo)
            {
                undo->push_back(removed);
            }
        }
    }
    auto& components = owner->GetComponents();
    for (size_t i = 0; i < kept.Components.size(); i++)
    {
        const auto& entry = kept.Components[i];
        std::shared_ptr<Component> component;
        if (entry.SnapshotIndex >= 0)
        {
            if (entry.SnapshotIndex >= static_cast<int>(before.size()))
            {
                continue;
            }
            component = before[entry.SnapshotIndex];
        }
        else
        {
            // Added while playing: the same component comes back, like the ones play edits removed
            component = entry.Object;
            if (std::find(components.begin(), components.end(), component) != components.end())
            {
                continue;
            }
            components.insert(components.begin() + std::min(i, components.size()), component);
            objectManager->RegisterComponent(component);
            if (owner->IsActive())
            {
                component->OnActiveChanged(true);
            }
            if (undo)
            {
                undo->push_back(UndoComponent::Added(owner, component.get()));
            }
        }
        const std::string current = UndoComponent::SaveState(component.get());
        if (!entry.State.empty() && current != entry.State)
        {
            const size_t index = std::find(components.begin(), components.end(), component) - components.begin();
            UndoComponent::Changed(owner, component.get(), entry.State)->Execute();
            // An added component is removed by its own undo
            if (undo && entry.SnapshotIndex >= 0 && index < components.size())
            {
                undo->push_back(UndoComponent::Changed(owner, components[index].get(), current));
            }
        }
    }
}

void Editor::ApplyKeptPlayEdits()
{
    if (m_playKept.empty())
    {
        return;
    }
    std::unordered_map<unsigned long long, GameObject*> objects;
    for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
    {
        objects[gameObject->GetId()] = gameObject.get();
    }

    std::vector<std::shared_ptr<Undo>> undo;
    int sceneObjects = 0;
    std::vector<std::shared_ptr<Prefab>> prefabs;
    for (const auto& [id, kept] : m_playKept)
    {
        if (kept.PrefabAsset)
        {
            // Spawned instances are gone by now, the prefab's own objects get the changes
            GameObject* object = kept.PrefabAsset->GetPrefabRoot();
            for (const auto& [index, name] : kept.Path)
            {
                if (object == nullptr)
                {
                    break;
                }
                const auto children = object->GetChildren();
                GameObject* next = index < children.size() && children[index]->GetName() == name ? children[index] : nullptr;
                // A child of the prefab renamed while playing, or children added at runtime before it
                for (size_t i = 0; next == nullptr && i < children.size(); i++)
                {
                    if (children[i]->GetName() == name)
                    {
                        next = children[i];
                    }
                }
                if (next == nullptr && index < children.size())
                {
                    next = children[index];
                }
                object = next;
            }
            if (object == nullptr)
            {
                Logger::Warning("Could not find {} in prefab {}, its changes made while playing are not kept", kept.Name, kept.PrefabAsset->GetFilename());
                continue;
            }
            // The prefab's file and instances keep their names, only parts can be renamed
            KeptPlayEdit part = kept;
            if (object == kept.PrefabAsset->GetPrefabRoot())
            {
                part.Name = object->GetName();
            }
            ApplyKeptPlayEdit(object, part, nullptr);
            if (std::find(prefabs.begin(), prefabs.end(), kept.PrefabAsset) == prefabs.end())
            {
                prefabs.push_back(kept.PrefabAsset);
            }
            continue;
        }
        auto object = objects.find(id);
        if (object == objects.end())
        {
            continue;
        }
        ApplyKeptPlayEdit(object->second, kept, &undo);
        sceneObjects++;
    }
    m_playKept.clear();

    if (!undo.empty())
    {
        AddUndoAction(std::make_shared<UndoGroup>(std::move(undo)));
    }
    if (sceneObjects > 0)
    {
        Logger::Info("Kept the changes made while playing to {} object(s), save the scene to keep them", sceneObjects);
    }
    for (const auto& prefab : prefabs)
    {
        // Writes the file and rebuilds every instance of it in the scene
        if (PrefabEditor::WritePrefab(prefab, prefab->GetPrefabRoot(), nullptr))
        {
            Logger::Info("Applied the changes made while playing to prefab {}", prefab->GetFilename());
            m_prefabEditor.Reload(prefab);
        }
        else
        {
            Logger::Error("Could not write the changes made while playing to prefab {}", prefab->GetFilename());
        }
    }
}

void Editor::PlayEditBar(GameObject* selected)
{
    const ImVec4 accent(0.45f, 0.75f, 1.0f, 1.0f);
    const PlayEditState state = GetPlayEditState(selected);
    GameObject* instanceRoot = selected ? selected->GetPrefabInstanceRoot() : nullptr;
    const std::shared_ptr<Prefab> prefab = instanceRoot ? instanceRoot->GetPrefab() : nullptr;

    if (state == PlayEditState::Kept)
    {
        if (prefab)
        {
            ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.5f, 1.0f), "\xef\x80\x8c  Kept: written to %s when the game stops", prefab->GetFilename().c_str()); // ICON_FA_CHECK
        }
        else
        {
            ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.5f, 1.0f), "\xef\x80\x8c  Kept: stays in the scene when the game stops"); // ICON_FA_CHECK
        }
        if (ImGui::SmallButton("Don't Keep"))
        {
            ForgetKeptPlayEdits(selected);
        }
    }
    else
    {
        ImGui::TextColored(accent, "\xef\x81\x8b  Playing: changes are undone when the game stops"); // ICON_FA_PLAY
        if (state == PlayEditState::Changed)
        {
            if (ImGui::SmallButton(prefab ? "Apply to Prefab" : "Keep Changes"))
            {
                KeepPlayEdits(selected);
            }
            if (prefab)
            {
                ImGui::SetItemTooltip("Writes the changes made to this instance while playing to %s when the game stops,\n"
                    "every instance gets them. Later changes can be kept again.", prefab->GetFilename().c_str());
            }
            else
            {
                ImGui::SetItemTooltip("Keeps the changes made to this object while playing, as they are now, when the game stops.\n"
                    "Save the scene afterwards. Later changes can be kept again.");
            }
        }
    }
    // Every changed object, prefab instances apply to their prefabs
    size_t notKept = 0;
    for (unsigned long long id : m_playEditedObjects)
    {
        GameObject* object = FindSceneObject(id);
        auto kept = m_playKept.find(id);
        if (object && (kept == m_playKept.end() || !IsKeptPlayEditCurrent(object, kept->second)))
        {
            notKept++;
        }
    }
    if (notKept > 0 && (state != PlayEditState::Changed || notKept > GetPlayEditGroup(selected).size()))
    {
        if (state != PlayEditState::None)
        {
            ImGui::SameLine();
        }
        const std::string label = "Keep All (" + std::to_string(notKept) + " object" + (notKept == 1 ? "" : "s") + ")";
        if (ImGui::SmallButton(label.c_str()))
        {
            KeepAllPlayEdits();
        }
        ImGui::SetItemTooltip("Keeps the changes made to every object while playing. Prefab instances write theirs to the prefab");
    }
    if (state != PlayEditState::None && selected->GetComponentOfType<ScriptComponent>())
    {
        ImGui::TextDisabled("Script variables listed under Variables are not kept, Properties are");
    }
}

void Editor::SetPropertyWindow(std::shared_ptr<PropertyWindow> propertyWindow)
{
    m_propertyWindow = propertyWindow;
}

void Editor::AddUndoAction(std::shared_ptr<Undo> undo)
{
    m_undoStack.push_back(undo);
}

void Editor::RecordEdit(const void* key, const std::function<std::shared_ptr<Undo>()>& createUndo)
{
    for (const auto& [pendingKey, undo] : m_pendingEdits)
    {
        if (pendingKey == key)
        {
            return;
        }
    }
    m_pendingEdits.emplace_back(key, createUndo());
}

void Editor::CommitPendingEdits()
{
    if (m_pendingEdits.empty() || ImGui::IsAnyItemActive())
    {
        return;
    }
    for (auto& [key, undo] : m_pendingEdits)
    {
        m_undoStack.push_back(undo);
    }
    m_pendingEdits.clear();
}

void Editor::UndoLast()
{
    // An edit that is still being made is the most recent one
    for (auto& [key, undo] : m_pendingEdits)
    {
        m_undoStack.push_back(undo);
    }
    m_pendingEdits.clear();

    if (m_undoStack.size() > m_undoFloor)
    {
        // Pop first, the action may add to or clear the stack while it runs
        std::shared_ptr<Undo> undo = m_undoStack.back();
        m_undoStack.pop_back();
        undo->Execute();
    }
}

void Editor::TruncateUndoStack(size_t size)
{
    m_pendingEdits.clear();
    while (m_undoStack.size() > size)
    {
        m_undoStack.pop_back();
    }
}
void Editor::TransformWindow()
{
    auto selectedObject = m_objectSelector.SelectedGameObject();

    Math::Matrix objectMatrix = selectedObject->GetParent() ? selectedObject->GetLocalMatrix() : selectedObject->GetWorldMatrix();

    std::vector<std::pair<GameObject*, Math::Matrix>> beforeUsed;
    std::vector<std::pair<GameObject*, Math::Matrix>> tempChildObjects;

    auto selectedGameObjectInverseMatrix = selectedObject->GetWorldMatrix().GetInverse();

    for (GameObject* selectedGameObject : m_objectSelector.GetSelectedGameObjects())
    {
        beforeUsed.emplace_back(selectedGameObject, selectedGameObject->GetWorldMatrix());

        if (selectedGameObject->GetId() != selectedObject->GetId() && m_objectSelector.IsAnyParentSelected(selectedGameObject) == false)
        {
            Math::Matrix localMatrix = selectedGameObject->GetWorldMatrix() * selectedGameObjectInverseMatrix;

            tempChildObjects.emplace_back(selectedGameObject, localMatrix);
        }
    }

    Math::Vector3 matrixTranslation, matrixRotation, matrixScale;
    EditorUtils::DecomposeMatrix(objectMatrix, matrixTranslation, matrixRotation, matrixScale);
    if (ImGui::InputFloat3("Position", matrixTranslation.Data(), "%.3f", ImGuiInputTextFlags_NoUndoRedo) ||
        ImGui::InputFloat3("Rotation", matrixRotation.Data(), "%.3f", ImGuiInputTextFlags_NoUndoRedo) ||
        ImGui::InputFloat3("Scale", matrixScale.Data(), "%.3f", ImGuiInputTextFlags_NoUndoRedo))
    {
        AddUndoAction(std::make_shared<UndoTransform>(beforeUsed));

        EditorUtils::RecomposeMatrix(objectMatrix, matrixTranslation, matrixRotation, matrixScale);

        if (selectedObject->GetParent())
        {
            selectedObject->SetWorldMatrix(objectMatrix * selectedObject->GetParentMatrix());
        }
        else
        {
            selectedObject->SetWorldMatrix(objectMatrix);
        }
        for (auto& [object, localMatrix] : tempChildObjects)
        {
            object->SetWorldMatrix(localMatrix * selectedObject->GetWorldMatrix());
        }
    }
}

void Editor::DrawObjectOutline(GameObject* gameObject, bool isChildOfSelected)
{
    if (gameObject->GetComponentOfType<MeshComponent>())
    {
        auto meshComponent = gameObject->GetComponentOfType<MeshComponent>();
        if (meshComponent->GetMesh())
        {
            auto minVec = meshComponent->GetMesh()->GetBoundingBoxMin();
            auto maxVec = meshComponent->GetMesh()->GetBoundingBoxMax();

            Math::Vector3 corners[8] = {
                Math::Vector3(minVec.x, minVec.y, minVec.z),
                Math::Vector3(minVec.x, minVec.y, maxVec.z),
                Math::Vector3(minVec.x, maxVec.y, minVec.z),
                Math::Vector3(minVec.x, maxVec.y, maxVec.z),
                Math::Vector3(maxVec.x, minVec.y, minVec.z),
                Math::Vector3(maxVec.x, minVec.y, maxVec.z),
                Math::Vector3(maxVec.x, maxVec.y, minVec.z),
                Math::Vector3(maxVec.x, maxVec.y, maxVec.z)
            };

            for (int i = 0; i < 8; ++i) 
            {
                Math::Vector4 corner4 = gameObject->GetWorldMatrix() * Math::Vector4(corners[i].x, corners[i].y, corners[i].z, 1.0f);
                corners[i].x = corner4.x;
                corners[i].y = corner4.y;
                corners[i].z = corner4.z;
            }

            int lineIndices[12][2] = {
                {0, 1}, {1, 3}, {3, 2}, {2, 0},
                {4, 5}, {5, 7}, {7, 6}, {6, 4},
                {0, 4}, {1, 5}, {2, 6}, {3, 7}
            };

            for (int i = 0; i < 12; ++i) {
                int idx1 = lineIndices[i][0];
                int idx2 = lineIndices[i][1];


                Math::Vector4 color = isChildOfSelected ? Math::Vector4(0.9f, 0.4f, 0.9f, 1.0f) : Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
                Render::DrawLine(corners[idx1], corners[idx2], color);
            }
        }
    }
    for (auto* child : gameObject->GetChildren())
    {
        DrawObjectOutline(child, true);
    }
}

void Editor::DrawGrid(float scale, int gridSize)
{
    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* colors = style.Colors;

    Math::Vector4 color(colors[ImGuiCol_FrameBgHovered].x, colors[ImGuiCol_FrameBgHovered].y, colors[ImGuiCol_FrameBgHovered].z,0.3f);


    const Math::Vector3 camera = Render::GetCameraPosition();
    Math::Vector3 cameraPos(Math::SnapToNearest(camera.Swizzle("xoz"), scale));
    Math::Vector3 offset(-gridSize * 0.5f * scale, 0.0f, -gridSize * 0.5f * scale);
    offset += cameraPos;
    // A floor at y = 0 (the effect preview's, a level's ground) changes depth by more than the line within a pixel at
    // grazing angles, the lines lost half their pixels to it and broke into dots. Each point moves a little along its own
    // view ray toward the camera: the same pixel, a nearer depth. Segments of one cell keep the lines on those rays
    const auto pulled = [&camera](const Math::Vector3& point) { return point + (camera - point) * 0.03f; };
    for (int i = 0; i < gridSize + 1; i++)
    {
        for (int j = 0; j < gridSize; j++)
        {
            Render::DrawLine(pulled(Math::Vector3(i * scale, 0, j * scale) + offset), pulled(Math::Vector3(i * scale, 0, (j + 1) * scale) + offset), color);
            Render::DrawLine(pulled(Math::Vector3(j * scale, 0, i * scale) + offset), pulled(Math::Vector3((j + 1) * scale, 0, i * scale) + offset), color);
        }
    }
}

void Editor::Viewport(bool enableObjectSelection)
{
    if (m_focusGameView)
    {
        ImGui::SetNextWindowFocus();
        m_focusGameView = false;
    }
    m_gameViewFocused = false;
    if (ImGui::Begin("Viewport"))
    {
        m_gameViewFocused = m_started && !m_gameFullscreen && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        ImVec2 imageSize = ImGui::GetContentRegionAvail();
        ImVec2 imagePos = ImGui::GetCursorScreenPos();
        ImVec2 currentSize = imageSize;
        if (currentSize.x != m_viewportTargetSize.x || currentSize.y != m_viewportTargetSize.y)
        {
            RenderManager::GetInstance()->OnViewportResize(Math::Vector2(imagePos.x, imagePos.y), Math::Vector2(currentSize.x, currentSize.y));
            m_viewportTargetSize = currentSize;
        }
        // Positions are desktop coordinates: moving the editor window moves the image without resizing it, and a stale
        // position offsets every mouse ray (picking selected the face next to the cursor)
        RenderManager::GetInstance()->SetViewportPos(Math::Vector2(imagePos.x, imagePos.y));
        ViewportContents(RenderManager::GetInstance()->GetDeviceResources()->GetPostSRV(), enableObjectSelection);
        // The game's GUI on top of its image when it plays in the panel
        if (m_started && !m_gameFullscreen)
        {
            RenderManager::GetInstance()->GetGuiManager()->Render(ImGui::GetWindowDrawList());
        }
        if (!m_started && m_levelBuilder.IsActive())
        {
            m_levelBuilder.ViewportGizmos();
        }
    }
    // Always, also when Begin returned false (a collapsed, hidden or clipped panel): a missing End left every
    // window after it nested inside the viewport's
    ImGui::End();
}

void Editor::ViewportContents(ID3D11ShaderResourceView* image, bool enableObjectSelection)
{
    m_isViewportHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
    // The prefab editor's view has no image before it was drawn once
    if (image)
    {
        ImGui::Image(image, ImGui::GetContentRegionAvail());
    }
    else
    {
        ImGui::Dummy(ImGui::GetContentRegionAvail());
    }
    if (enableObjectSelection && !m_started)
    {
        DrawViewportIcons();
    }
    else
    {
        m_viewportIcons.clear();
    }

    // Nothing is placed in a running game
    if (!m_started && ImGui::BeginDragDropTarget())
    {
        // Accept before delivery so the placement can be previewed while dragging
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSETS_BROWSER_ITEMS", ImGuiDragDropFlags_AcceptBeforeDelivery))
        {
            HandleViewportAssetDrop(payload);
        }
        // Textures dragged from the level builder palette
        if (!m_editingPrefab)
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("BRUSH_SURFACE", ImGuiDragDropFlags_AcceptBeforeDelivery))
            {
                m_levelBuilder.DropSurface(static_cast<const char*>(payload->Data), payload->IsDelivery());
            }
        }
        ImGui::EndDragDropTarget();
    }
    // Set again when the gizmo is drawn
    m_gizmoHovered = false;
    m_gizmoInUse = false;
    if (enableObjectSelection && m_objectSelector.SelectedGameObject())
    {
        m_objectSelector.HandleSelectedGameObject(this);
    }
}

void Editor::SwapContext(EditContext& context)
{
    std::swap(m_objectSelector, context.Selector);
    std::swap(m_editorCameraController, context.CameraController);
    std::swap(m_undoStack, context.UndoStack);
    std::swap(m_undoFloor, context.UndoFloor);
    std::swap(m_pendingEdits, context.PendingEdits);
    std::swap(m_propertyWindow, context.OpenPropertyWindow);
    std::swap(m_viewportIcons, context.ViewportIcons);
    std::swap(m_isViewportHovered, context.ViewportHovered);
    std::swap(m_gizmoHovered, context.GizmoHovered);
    std::swap(m_gizmoInUse, context.GizmoInUse);
    std::swap(m_hasKeyboardFocus, context.HasKeyboardFocus);
    std::swap(m_editingPrefab, context.EditingPrefab);
    std::swap(m_gizmoId, context.GizmoId);
    std::swap(m_hierarchyFilter, context.HierarchyFilter);
    // The filter's ranges point into its own text buffer
    m_hierarchyFilter.Build();
    context.HierarchyFilter.Build();
    std::swap(m_hierarchyAction, context.HierarchyActionPending);
    std::swap(m_hierarchyActionTarget, context.HierarchyActionTarget);
    std::swap(m_hierarchyRows, context.HierarchyRows);
    std::swap(m_hierarchyRowsLast, context.HierarchyRowsLast);
    std::swap(m_hierarchyAnchor, context.HierarchyAnchor);
    std::swap(m_hierarchyPendingClick, context.HierarchyPendingClick);
    std::swap(m_hierarchyLastActive, context.HierarchyLastActive);
    std::swap(m_hierarchyReveal, context.HierarchyReveal);
}

void Editor::ReplaceObjectReferences(const std::unordered_map<GameObject*, GameObject*>& replacements)
{
    const auto replace = [&](GameObject*& object)
    {
        auto it = replacements.find(object);
        if (it != replacements.end())
        {
            object = it->second;
        }
    };
    m_objectSelector.ReplaceObjectReferences(replacements);
    replace(m_hierarchyActionTarget);
    replace(m_hierarchyAnchor);
    replace(m_hierarchyPendingClick);
    replace(m_hierarchyLastActive);
    replace(m_hierarchyReveal);
    for (auto* rows : { &m_hierarchyRows, &m_hierarchyRowsLast })
    {
        for (GameObject*& row : *rows)
        {
            replace(row);
        }
        rows->erase(std::remove(rows->begin(), rows->end(), nullptr), rows->end());
    }
    m_viewportIcons.clear();
}

Math::Vector3 Editor::GetPositionInFontOfCamera(float distance)
{
    float minDistance = std::numeric_limits<float>::max();

    for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
    {
        std::shared_ptr<Mesh> mesh;
        if (auto meshComponent = object->GetComponentOfType<MeshComponent>())
        {
            if (meshComponent->GetMesh())
            {
                mesh = meshComponent->GetMesh()->m_root.m_mesh; // backm
            }
        }
        else if (auto terrainComponent = object->GetComponentOfType<TerrainComponent>())
        {
            //mesh = terrainComponent->GetMesh();
        }
        if (!mesh)
            continue;
        float distance;
        if (Intersection::MeshTriangles(mesh.get(), object->GetWorldMatrix(), Render::GetCameraPosition(), Render::GetCameraDirection(), distance))
        {
            if (distance < minDistance)
            {
                minDistance = distance;
            }
        }
    }

    if (minDistance > distance)
    {
        return Render::GetCameraPosition() + Render::GetCameraDirection() * distance;
    }
    return Render::GetCameraPosition() + Render::GetCameraDirection() * minDistance;
}

void Editor::PlaceReflectionProbes()
{
    static const std::string ParentName = "Reflection Probes (Auto)";
    // The probes placed last time go: their parent, and placed ones the user moved out of it. Probes placed by hand
    // stay and take their slots out of the budget
    std::vector<GameObject*> replaced;
    int kept = 0;
    for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
    {
        GameObject* gameObject = object.get();
        if (gameObject->GetParent() == nullptr && gameObject->GetName() == ParentName)
        {
            replaced.push_back(gameObject);
            continue;
        }
        const auto probe = gameObject->GetComponentOfType<ReflectionProbeComponent>();
        if (!probe)
        {
            continue;
        }
        const bool underParent = gameObject->GetParent() && gameObject->GetParent()->GetName() == ParentName;
        if (probe->GetProbe().AutoPlaced)
        {
            if (!underParent)
            {
                replaced.push_back(gameObject);
            }
        }
        else
        {
            if (underParent)
            {
                // Kept by the user, it must not go with the parent
                gameObject->SetParent(nullptr);
            }
            kept++;
        }
    }

    const std::vector<ReflectionProbePlacement::PlacedProbe> placed = ReflectionProbePlacement::Place(ReflectionProbeManager::MaxProbes - kept);

    std::vector<std::shared_ptr<Undo>> undo;
    if (!replaced.empty())
    {
        undo.push_back(std::make_shared<UndoDeleteGameObject>(replaced));
        GetObjectSelector()->SetSelectedGameObject(nullptr);
        for (GameObject* gameObject : replaced)
        {
            ObjectManager::GetInstance()->Destroy(gameObject);
        }
    }
    if (!placed.empty())
    {
        GameObject* parent = ObjectManager::GetInstance()->CreateObject(ParentName);
        for (size_t i = 0; i < placed.size(); i++)
        {
            GameObject* gameObject = ObjectManager::GetInstance()->CreateObject("Reflection Probe " + std::to_string(i + 1));
            gameObject->SetPosition(placed[i].Position);
            auto component = std::static_pointer_cast<ReflectionProbeComponent>(ComponentFactory::CreateComponent(gameObject, Component::Type::ReflectionProbe));
            component->SetProbe(placed[i].Probe);
            gameObject->AddComponent(component);
            gameObject->SetParent(parent);
        }
        undo.push_back(std::make_shared<UndoCreateGameObject>(parent));
    }
    if (!undo.empty())
    {
        AddUndoAction(std::make_shared<UndoGroup>(undo));
    }
}
#endif
