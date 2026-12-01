#include "ScriptComponent.h"
#include "src/IMGUI/imgui.h"
#include "PropertyWindowFactory.h"
#include <Windows.h>
#include "IOManager.h"
#include <shellapi.h>
#include "ResourceManager.h"
#ifdef EDITOR
#include "AssetBrowser.h"
#endif // EDITOR

ScriptComponent::ScriptComponent(GameObject* owner)
	: Component(owner)
{
}

ScriptComponent::ScriptComponent(GameObject* owner, ScriptComponent* scriptComponent)
    : Component(owner)
    , m_properties(scriptComponent->m_properties)
{
    SetScript(scriptComponent->GetScript());
}


void ScriptComponent::Start()
{
    if (m_script)
    {
        m_script->Start(m_owner, &m_properties);
    }
}

void ScriptComponent::Update(float deltaTime)
{
    if (m_script)
    {
        m_script->Update(deltaTime);
    }
}

void ScriptComponent::LateUpdate(float deltaTime)
{
    if (m_script)
    {
        m_script->LateUpdate(deltaTime);
    }
}

Json::Object ScriptComponent::SaveComponent()
{
    Json::Object object;

    if (m_script.get() != nullptr)
    {
        object.emplace("Script", m_script->GetFilename());
    }
    else
    {
        object.emplace("Script", "null");
    }

    if (!m_properties.empty())
    {
        Json::Object properties;
        for (const ScriptProperty& property : m_properties)
        {
            properties.emplace(property.Name, property.Save());
        }
        object.emplace("Properties", properties);
    }

    return std::move(object);
}

void ScriptComponent::LoadComponent(const rapidjson::Value& object)
{
    m_properties.clear();
    if (object.HasMember("Properties") && object["Properties"].IsObject())
    {
        // Windows.h defines GetObject, so the members are iterated directly
        const rapidjson::Value& properties = object["Properties"];
        for (auto it = properties.MemberBegin(); it != properties.MemberEnd(); ++it)
        {
            const auto& member = *it;
            ScriptProperty property;
            if (ScriptProperty::Load(member.name.GetString(), member.value, property))
            {
                m_properties.push_back(std::move(property));
            }
            else
            {
                Logger::Warning("Ignoring the saved script property {}, its data is broken", member.name.GetString());
            }
        }
    }

    if (object.HasMember("Script"))
    {
        std::string scriptName = object["Script"].GetString();
        if (scriptName != "null")
        {
            // Use the name from the file, the resource might still be loading on another thread
            m_script = std::make_shared<Script>();
            m_script->m_filename = scriptName;
        }
    }
}
#ifdef EDITOR
void ScriptComponent::ComponentEditor()
{
    std::string scriptName = m_script ? m_script->GetFilename() : "Null";
    ImGui::PushID(this);
    ImGui::Text(std::string("Script: " + scriptName).c_str());
    if (ImGui::Button("Select Script##Script"))
    {
        PropertyWindowFactory::SelectScript(this);
    }    
    
    if (m_script && ImGui::Button("Edit##Script"))
    {
        ShellExecute(0, 0, (IOManager::ProjectDirectory / "Scripts" / m_script->GetFilename()).wstring().c_str(), 0, 0, SW_SHOW);
    }

    

    if (m_script)
    {
        PropertiesEditor();
        if (m_script->IsStarted())
        {
            ImGui::SeparatorText("Variables");
        }
        m_script->EditVariables();
    }

    ImGui::PopID();
}

namespace
{
    // Assets dragged from the asset browser of the given type, by file name
    std::vector<std::string> AcceptAssetDrop(ResourceType type)
    {
        std::vector<std::string> files;
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSETS_BROWSER_ITEMS"))
            {
                const size_t count = payload->DataSize / sizeof(FileItem);
                const FileItem* items = static_cast<const FileItem*>(payload->Data);
                for (size_t i = 0; i < count; i++)
                {
                    if (!items[i].m_isFolder && items[i].m_type == type)
                    {
                        files.push_back(items[i].m_filename);
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
        return files;
    }

    const ImVec4 OverriddenColor(0.45f, 0.75f, 1.0f, 1.0f);

    // One value without its name, the widget fills the given width
    bool ValueEditor(const ScriptProperty& property, ScriptProperty::Value& value, float width)
    {
        ImGui::SetNextItemWidth(width);
        switch (property.Type)
        {
        case ScriptProperty::Kind::Number:
            return ImGui::DragScalar("##Value", ImGuiDataType_Double, &value.Number, 0.05f, nullptr, nullptr, "%.3g");
        case ScriptProperty::Kind::Boolean:
            return ImGui::Checkbox("##Value", &value.Boolean);
        case ScriptProperty::Kind::Vector3:
            return ImGui::DragFloat3("##Value", value.Vector.Data(), 0.05f);
        case ScriptProperty::Kind::String:
        {
            char buffer[256];
            strncpy_s(buffer, value.String.c_str(), _TRUNCATE);
            if (ImGui::InputText("##Value", buffer, sizeof(buffer)))
            {
                value.String = buffer;
                return true;
            }
            return false;
        }
        default:
        {
            // Asset: a file name, set by dropping a file from the asset browser or by typing it
            char buffer[256];
            strncpy_s(buffer, value.String.c_str(), _TRUNCATE);
            const std::string hint = "drop " + property.KindName() + " here";
            bool changed = false;
            if (ImGui::InputTextWithHint("##Value", hint.c_str(), buffer, sizeof(buffer)))
            {
                value.String = buffer;
                changed = true;
            }
            const auto dropped = AcceptAssetDrop(property.AssetType);
            if (!dropped.empty())
            {
                value.String = dropped.front();
                changed = true;
            }
            return changed;
        }
        }
    }
}

bool ScriptComponent::PropertyEditor(ScriptProperty& property, bool overridden, bool& reset)
{
    bool changed = false;
    const float labelWidth = std::min(140.0f, ImGui::GetContentRegionAvail().x * 0.4f);
    const auto contextMenu = [&]()
    {
        if (overridden && ImGui::BeginPopupContextItem("##PropertyContext"))
        {
            if (ImGui::MenuItem("Reset to the script's default"))
            {
                reset = true;
            }
            ImGui::EndPopup();
        }
        if (overridden && ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Changed on this object, right click to reset");
        }
    };

    if (overridden)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, OverriddenColor);
    }
    if (!property.IsList)
    {
        ImGui::AlignTextToFramePadding();
        // Selectable so the label can be right clicked
        ImGui::Selectable(property.Name.c_str(), false, ImGuiSelectableFlags_None, ImVec2(labelWidth - ImGui::GetStyle().ItemSpacing.x, 0.0f));
        if (overridden)
        {
            ImGui::PopStyleColor();
        }
        contextMenu();
        ImGui::SameLine(labelWidth);
        changed |= ValueEditor(property, property.Values.front(), ImGui::GetContentRegionAvail().x);
        return changed;
    }

    const std::string header = property.Name + "  (" + std::to_string(property.Values.size()) + " " + property.KindName() + ")###List";
    const bool open = ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
    if (overridden)
    {
        ImGui::PopStyleColor();
    }
    contextMenu();
    // Dropping several assets on the list adds them all
    if (property.Type == ScriptProperty::Kind::Asset)
    {
        for (const std::string& file : AcceptAssetDrop(property.AssetType))
        {
            ScriptProperty::Value value;
            value.String = file;
            property.Values.push_back(value);
            changed = true;
        }
    }
    if (!open)
    {
        return changed;
    }

    int remove = -1;
    int moveUp = -1;
    const float buttons = ImGui::GetFrameHeight() * 2.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    for (size_t i = 0; i < property.Values.size(); i++)
    {
        ImGui::PushID(static_cast<int>(i));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%d", static_cast<int>(i) + 1);
        ImGui::SameLine(ImGui::GetCursorPosX() + 24.0f);
        changed |= ValueEditor(property, property.Values[i], std::max(40.0f, ImGui::GetContentRegionAvail().x - buttons));
        ImGui::SameLine();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##Up", ImGuiDir_Up))
        {
            moveUp = static_cast<int>(i);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("X", ImVec2(ImGui::GetFrameHeight(), 0.0f)))
        {
            remove = static_cast<int>(i);
        }
        ImGui::PopID();
    }
    if (moveUp > 0)
    {
        std::swap(property.Values[moveUp], property.Values[moveUp - 1]);
        changed = true;
    }
    if (remove >= 0)
    {
        property.Values.erase(property.Values.begin() + remove);
        changed = true;
    }
    if (ImGui::SmallButton("+ Add"))
    {
        // A copy of the last element is usually the quickest start
        property.Values.push_back(property.Values.empty() ? ScriptProperty::Value() : property.Values.back());
        changed = true;
    }
    if (property.Type == ScriptProperty::Kind::Asset)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("or drop %s files on the list", property.KindName().c_str());
    }
    ImGui::TreePop();
    return changed;
}

void ScriptComponent::TakeOverRunningScript(ScriptComponent& previous)
{
    if (!previous.m_script || !previous.m_script->IsStarted() || !m_script || m_script->GetFilename() != previous.m_script->GetFilename())
    {
        return;
    }
    m_script = previous.m_script;
    m_script->SetPropertyOverrides(&m_properties);
    m_declared = previous.m_declared;
    m_declaredError = previous.m_declaredError;
    m_declaredFile = previous.m_declaredFile;
    m_declaredTime = previous.m_declaredTime;
    // The previous component's inspector may never have been drawn
    if (m_declared.empty() && m_declaredError.empty())
    {
        m_declaredFile = m_script->GetScriptFile();
        std::error_code error;
        m_declaredTime = std::filesystem::last_write_time(m_declaredFile, error);
        m_declared = Script::ReadDeclaredProperties(m_declaredFile, m_declaredError);
    }
    for (const ScriptProperty& declared : m_declared)
    {
        auto saved = std::find_if(m_properties.begin(), m_properties.end(), [&](const ScriptProperty& p) { return p.Name == declared.Name && p.SameType(declared); });
        m_script->SetLiveProperty(saved != m_properties.end() ? *saved : declared);
    }
}

void ScriptComponent::PropertiesEditor()
{
    // The file is read again when it changes, checked twice a second
    const double now = ImGui::GetTime();
    const std::filesystem::path file = m_script->GetScriptFile();
    if (file != m_declaredFile || now - m_declaredCheckTime > 0.5)
    {
        m_declaredCheckTime = now;
        std::error_code error;
        const auto writeTime = std::filesystem::last_write_time(file, error);
        if (file != m_declaredFile || (!error && writeTime != m_declaredTime))
        {
            m_declaredFile = file;
            m_declaredTime = writeTime;
            m_declaredError.clear();
            m_declared = error ? std::vector<ScriptProperty>() : Script::ReadDeclaredProperties(file, m_declaredError);
        }
    }

    if (!m_declaredError.empty())
    {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Could not read the script's properties:");
        ImGui::TextWrapped("%s", m_declaredError.c_str());
        ImGui::TextDisabled("Call Properties { ... } at the top of the file, before code that needs the game");
    }
    if (m_declared.empty())
    {
        return;
    }

    ImGui::SeparatorText("Properties");
    for (const ScriptProperty& declared : m_declared)
    {
        auto saved = std::find_if(m_properties.begin(), m_properties.end(), [&](const ScriptProperty& p) { return p.Name == declared.Name; });
        // A value saved with another type (the script changed it) is ignored, like when the game runs
        const bool overridden = saved != m_properties.end() && saved->SameType(declared);
        ScriptProperty property = overridden ? *saved : declared;

        ImGui::PushID(declared.Name.c_str());
        bool reset = false;
        const bool changed = PropertyEditor(property, overridden, reset);
        ImGui::PopID();

        if (reset)
        {
            m_properties.erase(saved);
            m_script->SetLiveProperty(declared);
            continue;
        }
        if (!changed)
        {
            continue;
        }
        // Only values that differ from the script's default are saved, so changing a default in the script reaches every object
        if (saved != m_properties.end())
        {
            m_properties.erase(saved);
        }
        if (!property.SameValues(declared))
        {
            m_properties.push_back(property);
        }
        m_script->SetLiveProperty(property);
    }

    // Values saved for properties the script no longer declares
    const auto isDeclared = [this](const ScriptProperty& property)
    {
        return std::any_of(m_declared.begin(), m_declared.end(), [&](const ScriptProperty& d) { return d.Name == property.Name && d.SameType(property); });
    };
    const auto unused = std::count_if(m_properties.begin(), m_properties.end(), [&](const ScriptProperty& p) { return !isDeclared(p); });
    if (unused > 0)
    {
        ImGui::TextDisabled("%d saved value(s) the script no longer declares", static_cast<int>(unused));
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove"))
        {
            m_properties.erase(std::remove_if(m_properties.begin(), m_properties.end(), [&](const ScriptProperty& p) { return !isDeclared(p); }), m_properties.end());
        }
    }
}
#endif // EDITOR


#define IF_NULL_RETURN(nullcheck, returnValue) if (nullcheck == nullptr) return returnValue


std::string ScriptComponent::GetComponentName()
{
    IF_NULL_RETURN(m_script,"Script Component");

    const std::string& input = m_script->GetFilename();
    //std::string result;

    //for (size_t i = 0; i < input.length(); ++i) {
    //    if (i > 0 && std::islower(input[i - 1]) && std::isupper(input[i])) {
    //        result += ' ';
    //    }
    //    result += input[i];
    //}
    //result += " ##script";
    return input;
}

void ScriptComponent::SetScript(std::shared_ptr<Script> script)
{
    // Every component runs its own instance of the script, the resource is only a template.
    // Sharing the resource would make all objects using the script share one lua state.
    if (script)
    {
        m_script = std::make_shared<Script>();
        m_script->m_filename = script->GetFilename();
        m_script->SetPath(script->GetPath());
    }
    else
    {
        m_script = nullptr;
    }
}
