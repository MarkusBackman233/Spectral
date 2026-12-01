#include "Script.h"
#include "IOManager.h"
#include "SpectralAssert.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "iRender.h"
#include "InputManager.h"
#include "Editor.h"
#include "Vector2.h"
#include "Vector4.h"
#include "CharacterControllerComponent.h"
#include "ComponentFactory.h"
#include "MeshComponent.h"
#include "LightComponent.h"
#include "EffectComponent.h"
#include "iPhysics.h"
#include "RigidbodyComponent.h"
#include "AudioSourceComponent.h"
#include "AnimatorComponent.h"
#include "NavmeshActorComponent.h"
#include "RagdollComponent.h"
#include "ArmIKComponent.h"
#include "VehicleComponent.h"
#include "GrabbableComponent.h"
#include "GrabberComponent.h"
#include "RopeComponent.h"
#include "ScriptComponent.h"
#include "ResourceManager.h"
#include "NavigationManager.h"
#include "RenderManager.h"
#include "PerspectiveCamera.h"
#include "PhysXManager.h"
#include "TimeManager.h"
#include "MathFunctions.h"
#include "UIManager.h"
#include "src/IMGUI/imgui.h"
#include "StringUtils.h"
#include "LuaUtilLibrary.h"
#include "TerrainComponent.h"
#include "TreeCutting.h"
#include "CompoundBodyComponent.h"
#include <random>
#include <regex>
#include <fstream>
#include <sstream>

namespace
{
    // Runtime state shared between every script instance, each script has its own lua state
    std::unordered_map<std::string, double> s_globalNumbers;
    std::unordered_map<std::string, std::string> s_globalStrings;

    struct SoundEmitter
    {
        std::string Clip;
        GameObject* Object = nullptr;
        std::shared_ptr<AudioSourceComponent> Audio;
        float LastPlayTime = 0.0f;
    };
    std::vector<SoundEmitter> s_soundPool;
    std::unordered_set<std::string> s_missingSounds;
    constexpr size_t MaxEmittersPerClip = 6;

    bool s_cursorLocked = false;
    bool s_cursorHidden = false;
    bool s_cursorClipped = false;

    bool s_restartRequested = false;
    float s_timeScale = 1.0f;

    GameObject* GetThis(sol::this_state ts)
    {
        sol::state_view lua(ts);
        sol::object thisObject = lua["This"];
        if (thisObject.is<GameObject*>())
        {
            return thisObject.as<GameObject*>();
        }
        return nullptr;
    }

    // Where the game's view starts in the main window: 0 when the game fills it, the viewport panel's corner when it
    // plays in the editor's panel. Script positions are pixels of the game's view
    Math::Vector2 GameViewOrigin()
    {
        const ImVec2 windowPosition = ImGui::GetMainViewport()->Pos;
        return Render::GetViewportPosition() - Math::Vector2(windowPosition.x, windowPosition.y);
    }

    Math::Vector2 GameToWindow(float x, float y)
    {
        return GameViewOrigin() + Math::Vector2(x, y);
    }

    Math::Vector3 WorldToScreen(const Math::Vector3& position)
    {
        const Math::Matrix viewProjection = Render::GetViewMatrix() * Render::GetProjectionMatrix();
        const float in[4] = { position.x, position.y, position.z, 1.0f };
        float clip[4]{};
        for (int column = 0; column < 4; column++)
        {
            for (int row = 0; row < 4; row++)
            {
                clip[column] += in[row] * viewProjection.data[row][column];
            }
        }
        if (clip[3] <= 0.01f)
        {
            return Math::Vector3(0.0f, 0.0f, 0.0f); // behind the camera
        }
        const float ndcX = clip[0] / clip[3];
        const float ndcY = clip[1] / clip[3];
        // Pixels of the game's view, like the Draw functions take
        const Math::Vector2 size = Render::GetViewportSizef();
        const float onScreen = (ndcX >= -1.0f && ndcX <= 1.0f && ndcY >= -1.0f && ndcY <= 1.0f) ? 1.0f : 0.5f;
        return Math::Vector3(
            (ndcX * 0.5f + 0.5f) * size.x,
            (1.0f - (ndcY * 0.5f + 0.5f)) * size.y,
            onScreen);
    }

    // Mouse cursor in pixels of the game's view, like WorldToScreen and the Draw functions
    Math::Vector2 GetMousePosition()
    {
        // ImGui's position also follows scripted editor input (-editorscript), it's in desktop coordinates
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsMousePosValid(&io.MousePos))
        {
            const ImVec2 windowPosition = ImGui::GetMainViewport()->Pos;
            return Math::Vector2(io.MousePos.x - windowPosition.x, io.MousePos.y - windowPosition.y) - GameViewOrigin();
        }
        POINT cursor{};
        HWND window = Render::GetWindowHandle();
        if (window == nullptr || !GetCursorPos(&cursor) || !ScreenToClient(window, &cursor))
        {
            return Math::Vector2(0.0f, 0.0f);
        }
        return Math::Vector2(static_cast<float>(cursor.x), static_cast<float>(cursor.y)) - GameViewOrigin();
    }

    // Camera ray through a pixel of the game's view: origin on the near plane and a unit direction
    std::tuple<Math::Vector3, Math::Vector3> ScreenPointToRay(float x, float y)
    {
        const Math::Vector2 size = Render::GetViewportSizef();
        const float ndcX = size.x > 0.0f ? x / size.x * 2.0f - 1.0f : 0.0f;
        const float ndcY = size.y > 0.0f ? 1.0f - y / size.y * 2.0f : 0.0f;
        const Math::Matrix inverse = (Render::GetViewMatrix() * Render::GetProjectionMatrix()).GetInverse();
        const auto unproject = [&](float depth)
        {
            const float in[4] = { ndcX, ndcY, depth, 1.0f };
            float out[4]{};
            for (int column = 0; column < 4; column++)
            {
                for (int row = 0; row < 4; row++)
                {
                    out[column] += in[row] * inverse.data[row][column];
                }
            }
            return Math::Vector3(out[0], out[1], out[2]) / out[3];
        };
        const Math::Matrix cameraMatrix = Render::GetViewMatrix().GetInverse();
        const Math::Vector3 origin = cameraMatrix.GetPosition();
        // Depth 0 and 1 work for both depth conventions, the point in front of the camera decides the direction
        Math::Vector3 direction = unproject(0.5f) - origin;
        if (direction.LengthSquared() < 1e-12f)
        {
            direction = cameraMatrix.GetFront();
        }
        direction = direction.GetNormal();
        if (direction.Dot(cameraMatrix.GetFront()) < 0.0f)
        {
            direction = -direction;
        }
        return { origin, direction };
    }

    PxRigidActor* GetActor(GameObject* gameObject)
    {
        if (gameObject == nullptr || !ObjectManager::GetInstance()->IsAlive(gameObject))
        {
            return nullptr;
        }
        if (auto mesh = gameObject->GetMeshComponent())
        {
            return mesh->GetActor();
        }
        return nullptr;
    }
}

Script::Script()
{
}

bool Script::Load(const std::filesystem::path& file)
{
    // Scripts outside the Scripts folder are found through their path
    m_path = file;
    return true;
}

template<typename... Args>
sol::protected_function_result Script::CallFunction(const char* functionName, Args&&... args)
{
    sol::protected_function function = m_lua[functionName];
    if (!function.valid())
    {
        return sol::protected_function_result();
    }
    sol::protected_function_result result = function(std::forward<Args>(args)...);
    if (!result.valid())
    {
        sol::error err = result;
        Logger::Error(std::string("Lua error in ") + GetFilename() + " (" + functionName + "): " + err.what());
#ifdef EDITOR
        Editor::GetInstance()->StopSimulation();
#endif
    }
    return result;
}

void Script::Start(GameObject* GameObject, const std::vector<ScriptProperty>* overrides)
{
    m_started = false;
    m_propertyTables.clear();
    m_propertyOverrides = overrides;
    m_lua = sol::state();

    // Bindings and globals have to exist before the file runs, top level code in scripts can use them
    SetBindings();
    m_lua["This"] = GameObject;
    m_lua["Input"] = InputManager::GetInstance();
    m_lua["Navigation"] = NavigationManager::GetInstance();
    m_lua["package"]["path"] = m_lua["package"]["path"].get<std::string>() +";" + (IOManager::ProjectDirectory / "Scripts/?.lua").string();
    m_builtInGlobals.clear();
    for (const auto& [key, value] : m_lua.globals())
    {
        if (key.get_type() == sol::type::string)
        {
            m_builtInGlobals.insert(key.as<std::string>());
        }
    }

    ReloadScript();
    m_started = true;

    CallFunction("Start");
}

void Script::Update(float deltaTime)
{
    if (!m_started)
    {
        return;
    }
    CallFunction("Update", deltaTime);
}

void Script::LateUpdate(float deltaTime)
{
    if (!m_started)
    {
        return;
    }
    CallFunction("LateUpdate", deltaTime);
}

// ---- Script properties

namespace
{
    struct PropertyKindName
    {
        const char* Name;
        ScriptProperty::Kind Type;
        ResourceType AssetType;
    };
    // The first name of an asset type is the one that is saved
    const PropertyKindName PropertyKindNames[] =
    {
        { "number", ScriptProperty::Kind::Number, ResourceType::Num },
        { "boolean", ScriptProperty::Kind::Boolean, ResourceType::Num },
        { "bool", ScriptProperty::Kind::Boolean, ResourceType::Num },
        { "string", ScriptProperty::Kind::String, ResourceType::Num },
        { "vector3", ScriptProperty::Kind::Vector3, ResourceType::Num },
        { "audio", ScriptProperty::Kind::Asset, ResourceType::Audio },
        { "sound", ScriptProperty::Kind::Asset, ResourceType::Audio },
        { "animation", ScriptProperty::Kind::Asset, ResourceType::Animation },
        { "prefab", ScriptProperty::Kind::Asset, ResourceType::Prefab },
        { "material", ScriptProperty::Kind::Asset, ResourceType::Material },
        { "model", ScriptProperty::Kind::Asset, ResourceType::Model },
        { "texture", ScriptProperty::Kind::Asset, ResourceType::Texture },
        { "scene", ScriptProperty::Kind::Asset, ResourceType::Scene },
        { "script", ScriptProperty::Kind::Asset, ResourceType::Script },
    };

    constexpr const char* PropertyMarker = "__property";

    // The kind of a plain value, false for values that can't be a property (tables, functions, other usertypes)
    bool InferPropertyKind(const sol::object& value, ScriptProperty::Kind& kind)
    {
        switch (value.get_type())
        {
        case sol::type::number: kind = ScriptProperty::Kind::Number; return true;
        case sol::type::boolean: kind = ScriptProperty::Kind::Boolean; return true;
        case sol::type::string: kind = ScriptProperty::Kind::String; return true;
        case sol::type::userdata:
            if (value.is<Math::Vector3>())
            {
                kind = ScriptProperty::Kind::Vector3;
                return true;
            }
            return false;
        default: return false;
        }
    }

    bool ReadPropertyValue(ScriptProperty::Kind kind, const sol::object& object, ScriptProperty::Value& value)
    {
        switch (kind)
        {
        case ScriptProperty::Kind::Number:
            if (object.get_type() != sol::type::number) return false;
            value.Number = object.as<double>();
            return true;
        case ScriptProperty::Kind::Boolean:
            if (object.get_type() != sol::type::boolean) return false;
            value.Boolean = object.as<bool>();
            return true;
        case ScriptProperty::Kind::Vector3:
            if (object.get_type() != sol::type::userdata || !object.is<Math::Vector3>()) return false;
            value.Vector = object.as<Math::Vector3>();
            return true;
        default:
            if (object.get_type() != sol::type::string) return false;
            value.String = object.as<std::string>();
            return true;
        }
    }

    sol::object PropertyValueToLua(const ScriptProperty& property, const ScriptProperty::Value& value, lua_State* L)
    {
        switch (property.Type)
        {
        case ScriptProperty::Kind::Number: return sol::make_object(L, value.Number);
        case ScriptProperty::Kind::Boolean: return sol::make_object(L, value.Boolean);
        case ScriptProperty::Kind::Vector3: return sol::make_object(L, value.Vector);
        default: return sol::make_object(L, value.String);
        }
    }

    void FillPropertyList(const ScriptProperty& property, sol::table& table)
    {
        table.clear();
        for (size_t i = 0; i < property.Values.size(); i++)
        {
            table[i + 1] = PropertyValueToLua(property, property.Values[i], table.lua_state());
        }
    }

    sol::object PropertyToLua(const ScriptProperty& property, lua_State* L)
    {
        if (property.IsList)
        {
            sol::table table(L, sol::create);
            FillPropertyList(property, table);
            return table;
        }
        return property.Values.empty() ? sol::object(sol::lua_nil) : PropertyValueToLua(property, property.Values.front(), L);
    }

    // A value of the table given to Properties: a plain value, an array of plain values, or what Asset / List made
    bool ParsePropertyDeclaration(const std::string& name, const sol::object& object, ScriptProperty& property)
    {
        property = ScriptProperty();
        property.Name = name;
        if (object.get_type() != sol::type::table)
        {
            property.Values.emplace_back();
            return InferPropertyKind(object, property.Type) && ReadPropertyValue(property.Type, object, property.Values.front());
        }

        const sol::table table = object.as<sol::table>();
        sol::object defaults = table;
        if (table[PropertyMarker].get_or(false))
        {
            if (!ScriptProperty::ParseKind(table["kind"].get_or(std::string()), property.Type, property.AssetType))
            {
                return false;
            }
            property.IsList = table["list"].get_or(false);
            defaults = table["default"];
        }
        else
        {
            // A plain array, the kind comes from its first element
            property.IsList = true;
            if (table.size() == 0 || !InferPropertyKind(table[1], property.Type))
            {
                return false;
            }
        }

        if (!property.IsList)
        {
            property.Values.emplace_back();
            if (defaults.valid() && defaults.get_type() != sol::type::lua_nil && !ReadPropertyValue(property.Type, defaults, property.Values.front()))
            {
                Logger::Error("The default of property {} isn't a {}", name, property.KindName());
            }
            return true;
        }
        if (defaults.get_type() == sol::type::table)
        {
            const sol::table list = defaults.as<sol::table>();
            for (size_t i = 1; i <= list.size(); i++)
            {
                ScriptProperty::Value value;
                if (ReadPropertyValue(property.Type, list[i], value))
                {
                    property.Values.push_back(value);
                }
                else
                {
                    Logger::Error("Element {} of property {} isn't a {}", i, name, property.KindName());
                }
            }
        }
        return true;
    }

    // Asset(kind, default) and List(kind, defaults) return these tables, Properties reads them
    sol::table MakePropertyMarker(lua_State* L, const std::string& kind, bool list, const sol::object& defaults)
    {
        sol::table marker(L, sol::create);
        marker[PropertyMarker] = true;
        marker["kind"] = kind;
        marker["list"] = list;
        marker["default"] = defaults;
        return marker;
    }

    const char* PropertyReadSentinel = "__SPECTRAL_PROPERTIES_READ__";
}

bool ScriptProperty::ParseKind(const std::string& name, Kind& kind, ResourceType& assetType)
{
    for (const auto& entry : PropertyKindNames)
    {
        if (StringUtils::StringEqualsCaseInsensitive(name, entry.Name))
        {
            kind = entry.Type;
            assetType = entry.AssetType;
            return true;
        }
    }
    return false;
}

std::string ScriptProperty::KindName() const
{
    for (const auto& entry : PropertyKindNames)
    {
        if (entry.Type == Type && entry.AssetType == AssetType)
        {
            return entry.Name;
        }
    }
    return "string";
}

bool ScriptProperty::SameValues(const ScriptProperty& other) const
{
    if (!SameType(other) || Values.size() != other.Values.size())
    {
        return false;
    }
    for (size_t i = 0; i < Values.size(); i++)
    {
        const Value& a = Values[i];
        const Value& b = other.Values[i];
        switch (Type)
        {
        case Kind::Number: if (static_cast<float>(a.Number) != static_cast<float>(b.Number)) return false; break;
        case Kind::Boolean: if (a.Boolean != b.Boolean) return false; break;
        case Kind::Vector3: if (a.Vector.x != b.Vector.x || a.Vector.y != b.Vector.y || a.Vector.z != b.Vector.z) return false; break;
        default: if (a.String != b.String) return false; break;
        }
    }
    return true;
}

Json::Object ScriptProperty::Save() const
{
    Json::Array values;
    for (const Value& value : Values)
    {
        switch (Type)
        {
        case Kind::Number: values.push_back(static_cast<float>(value.Number)); break;
        case Kind::Boolean: values.push_back(value.Boolean); break;
        case Kind::Vector3: values.push_back(Json::Array{ value.Vector.x, value.Vector.y, value.Vector.z }); break;
        default: values.push_back(value.String); break;
        }
    }
    Json::Object object;
    object.emplace("Kind", KindName());
    object.emplace("List", IsList);
    object.emplace("Values", values);
    return object;
}

bool ScriptProperty::Load(const std::string& name, const rapidjson::Value& object, ScriptProperty& property)
{
    property = ScriptProperty();
    property.Name = name;
    if (!object.IsObject() || !object.HasMember("Kind") || !object["Kind"].IsString() ||
        !ParseKind(object["Kind"].GetString(), property.Type, property.AssetType))
    {
        return false;
    }
    property.IsList = object.HasMember("List") && object["List"].IsBool() && object["List"].GetBool();
    if (!object.HasMember("Values") || !object["Values"].IsArray())
    {
        return false;
    }
    for (const auto& json : object["Values"].GetArray())
    {
        Value value;
        switch (property.Type)
        {
        case Kind::Number:
            if (!json.IsNumber()) continue;
            value.Number = json.GetDouble();
            break;
        case Kind::Boolean:
            if (!json.IsBool()) continue;
            value.Boolean = json.GetBool();
            break;
        case Kind::Vector3:
            if (!json.IsArray() || json.Size() != 3 || !json[0].IsNumber() || !json[1].IsNumber() || !json[2].IsNumber()) continue;
            value.Vector = Math::Vector3(json[0].GetFloat(), json[1].GetFloat(), json[2].GetFloat());
            break;
        default:
            if (!json.IsString()) continue;
            value.String = json.GetString();
            break;
        }
        property.Values.push_back(value);
    }
    if (!property.IsList && property.Values.size() != 1)
    {
        return false;
    }
    return true;
}

sol::table Script::DeclareProperties(const sol::table& declaration, sol::this_state state)
{
    lua_State* L = state;
    sol::table result(L, sol::create);
    for (const auto& [key, value] : declaration)
    {
        if (key.get_type() != sol::type::string)
        {
            continue;
        }
        const std::string name = key.as<std::string>();
        ScriptProperty property;
        if (!ParsePropertyDeclaration(name, value, property))
        {
            // Not something the editor can show (a table of tables, a function...), the script still gets it
            result[name] = value;
            continue;
        }

        if (m_declaredProperties)
        {
            m_declaredProperties->push_back(property);
        }
        else if (m_propertyOverrides)
        {
            for (const ScriptProperty& saved : *m_propertyOverrides)
            {
                if (saved.Name == name && saved.SameType(property))
                {
                    property.Values = saved.Values;
                    break;
                }
            }
        }
        result[name] = PropertyToLua(property, L);
    }
    m_propertyTables.push_back(result);
    return result;
}

void Script::SetLiveProperty(const ScriptProperty& property)
{
    if (!m_started)
    {
        return;
    }
    for (sol::table& table : m_propertyTables)
    {
        sol::object current = table[property.Name];
        if (current.get_type() == sol::type::lua_nil)
        {
            continue;
        }
        // Lists are refilled in place, the script may hold on to the table
        if (property.IsList && current.get_type() == sol::type::table)
        {
            sol::table list = current.as<sol::table>();
            FillPropertyList(property, list);
        }
        else
        {
            table[property.Name] = PropertyToLua(property, table.lua_state());
        }
    }
}

std::filesystem::path Script::GetScriptFile() const
{
    auto filepath = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Script>().Folder / m_filename;
    if (!std::filesystem::exists(filepath) && !m_path.empty())
    {
        filepath = m_path;
    }
    return filepath;
}

#ifdef EDITOR
std::vector<ScriptProperty> Script::ReadDeclaredProperties(const std::filesystem::path& file, std::string& error)
{
    std::vector<ScriptProperty> properties;
    error.clear();

    Script probe;
    probe.SetBindings();
    probe.m_declaredProperties = &properties;
    // The first Properties call ends the run, the rest of the file (and the game's functions) don't run
    probe.m_lua.script(std::string("local declare = Properties\nProperties = function(t) declare(t) error('") + PropertyReadSentinel + "', 0) end");

    auto result = probe.m_lua.safe_script_file(file.string(), sol::script_pass_on_error);
    if (!result.valid())
    {
        sol::error luaError = result;
        const std::string message = luaError.what();
        if (message.find(PropertyReadSentinel) == std::string::npos)
        {
            properties.clear();
            error = message;
            return properties;
        }
    }

    // Lua tables have no order, the properties are listed like in the file
    std::ifstream stream(file);
    std::stringstream buffer;
    buffer << stream.rdbuf();
    const std::string text = buffer.str();
    const auto position = [&text](const std::string& name)
    {
        std::string escaped;
        for (char c : name)
        {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
            {
                escaped += '\\';
            }
            escaped += c;
        }
        const std::regex pattern("(^|[^A-Za-z0-9_\\.])" + escaped + "\\s*=[^=]");
        std::smatch match;
        return std::regex_search(text, match, pattern) ? static_cast<size_t>(match.position(0)) : std::string::npos;
    };
    std::vector<std::pair<size_t, ScriptProperty>> sorted;
    for (auto& property : properties)
    {
        sorted.emplace_back(position(property.Name), std::move(property));
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b)
    {
        return a.first != b.first ? a.first < b.first : a.second.Name < b.second.Name;
    });
    properties.clear();
    for (auto& [position, property] : sorted)
    {
        properties.push_back(std::move(property));
    }
    return properties;
}
#endif

#ifdef EDITOR
namespace
{
    // A variable of a running script: a global (Index 0), or a local of the script's file that its functions use
    // (upvalue Index of Owner). Locals are shared by every function of the script, writing one through any of them
    // changes it for all
    struct ScriptVariable
    {
        std::string Name;
        sol::function Owner;
        int Index = 0;
    };

    bool IsEditableValue(lua_State* L, int index)
    {
        const int type = lua_type(L, index);
        return type == LUA_TNUMBER || type == LUA_TBOOLEAN || type == LUA_TSTRING ||
            (type == LUA_TUSERDATA && sol::stack::check<Math::Vector3>(L, index, sol::no_panic));
    }
}

void Script::EditVariables()
{
    if (!m_started)
    {
        ImGui::TextDisabled("Its variables can be changed here while the game plays");
        return;
    }
    lua_State* L = m_lua.lua_state();
    std::vector<ScriptVariable> variables;
    std::unordered_set<std::string> names;
    std::unordered_set<const void*> visited;

    // The upvalues of a function, and of the functions among them (local helper functions)
    std::function<void(const sol::function&)> visit = [&](const sol::function& function)
    {
        function.push(L);
        if (!visited.insert(lua_topointer(L, -1)).second)
        {
            lua_pop(L, 1);
            return;
        }
        std::vector<sol::function> nested;
        for (int i = 1;; i++)
        {
            const char* name = lua_getupvalue(L, -1, i);
            if (name == nullptr)
            {
                break;
            }
            // C functions have unnamed upvalues, compiler temporaries are in parentheses
            const bool named = name[0] != 0 && name[0] != '(';
            if (named && lua_type(L, -1) == LUA_TFUNCTION)
            {
                nested.emplace_back(L, -1);
            }
            else if (named && IsEditableValue(L, -1) && names.insert(name).second)
            {
                variables.push_back(ScriptVariable{ name, function, i });
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        for (const sol::function& inner : nested)
        {
            visit(inner);
        }
    };

    std::vector<sol::function> functions;
    for (const auto& [key, value] : m_lua.globals())
    {
        if (key.get_type() != sol::type::string)
        {
            continue;
        }
        const std::string name = key.as<std::string>();
        if (m_builtInGlobals.count(name) > 0)
        {
            continue;
        }
        if (value.get_type() == sol::type::function)
        {
            functions.push_back(value.as<sol::function>());
            continue;
        }
        value.push(L);
        const bool editable = IsEditableValue(L, -1);
        lua_pop(L, 1);
        if (editable && names.insert(name).second)
        {
            variables.push_back(ScriptVariable{ name, sol::function(), 0 });
        }
    }
    for (const sol::function& function : functions)
    {
        visit(function);
    }
    if (variables.empty())
    {
        ImGui::TextDisabled("No variables (numbers, booleans, strings, Vector3)");
        return;
    }
    std::sort(variables.begin(), variables.end(), [](const ScriptVariable& a, const ScriptVariable& b) { return a.Name < b.Name; });

    // The value is on the stack while the widget is drawn, a changed one is pushed and written back
    const auto write = [&](const ScriptVariable& variable, const auto& value)
    {
        if (variable.Index == 0)
        {
            m_lua[variable.Name] = value;
            return;
        }
        variable.Owner.push(L);
        sol::stack::push(L, value);
        lua_setupvalue(L, -2, variable.Index);
        lua_pop(L, 1);
    };
    for (const ScriptVariable& variable : variables)
    {
        if (variable.Index == 0)
        {
            lua_getglobal(L, variable.Name.c_str());
        }
        else
        {
            variable.Owner.push(L);
            lua_getupvalue(L, -1, variable.Index);
            lua_remove(L, -2);
        }
        ImGui::PushID(variable.Name.c_str());
        const char* label = variable.Name.c_str();
        switch (lua_type(L, -1))
        {
        case LUA_TNUMBER:
        {
            double number = lua_tonumber(L, -1);
            if (ImGui::DragScalar(label, ImGuiDataType_Double, &number, 0.05f))
            {
                write(variable, number);
            }
            break;
        }
        case LUA_TBOOLEAN:
        {
            bool flag = lua_toboolean(L, -1) != 0;
            if (ImGui::Checkbox(label, &flag))
            {
                write(variable, flag);
            }
            break;
        }
        case LUA_TSTRING:
        {
            char buffer[256];
            strncpy_s(buffer, lua_tostring(L, -1), _TRUNCATE);
            if (ImGui::InputText(label, buffer, sizeof(buffer)))
            {
                write(variable, std::string(buffer));
            }
            break;
        }
        default:
        {
            Math::Vector3 vector = sol::stack::get<Math::Vector3>(L, -1);
            if (ImGui::DragFloat3(label, vector.Data(), 0.05f))
            {
                write(variable, vector);
            }
            break;
        }
        }
        ImGui::PopID();
        lua_pop(L, 1);
    }
}
#endif

void Script::OnContact(GameObject* other, float impulse, const Math::Vector3& position)
{
    if (!m_started)
    {
        return;
    }
    CallFunction("OnContact", other, impulse, position);
}

void Script::OnTriggerEnter(GameObject* other)
{
    if (m_started)
    {
        CallFunction("OnTriggerEnter", other);
    }
}

void Script::OnTriggerStay(GameObject* other)
{
    if (m_started)
    {
        CallFunction("OnTriggerStay", other);
    }
}

void Script::OnTriggerLeave(GameObject* other)
{
    if (m_started)
    {
        CallFunction("OnTriggerLeave", other);
    }
}

sol::object Script::CallOnMessage(const std::string& name, const sol::object& value, GameObject* sender)
{
    if (!m_started)
    {
        return sol::object();
    }
    auto result = CallFunction("OnMessage", name, value, sender);
    if (result.valid() && result.return_count() > 0)
    {
        return result.get<sol::object>();
    }
    return sol::object();
}

double Script::OnMessage(const std::string& name, double value, GameObject* sender)
{
    const sol::object result = CallOnMessage(name, sol::make_object(m_lua, value), sender);
    return result.valid() && result.get_type() == sol::type::number ? result.as<double>() : 0.0;
}

void Script::ResetRuntimeState()
{
    s_globalNumbers.clear();
    s_globalStrings.clear();
    s_soundPool.clear(); // the emitters are destroyed by the object manager on reset
    s_restartRequested = false;
    s_timeScale = 1.0f;
    UIManager::GetInstance()->Reset();
    SetCursorLocked(false);
    if (auto camera = dynamic_cast<PerspectiveCamera*>(Render::GetCamera()))
    {
        camera->m_fov = Math::ConvertToRadians(90.0f);
    }
}

void Script::UpdateRuntimeState(float deltaTime)
{
    UIManager::GetInstance()->Update(deltaTime);
    ApplyCursorLock();
}

float Script::GetTimeScale()
{
    return s_timeScale;
}

bool Script::ConsumeRestartRequest()
{
    bool requested = s_restartRequested;
    s_restartRequested = false;
    return requested;
}

void Script::SetCursorLocked(bool locked)
{
    s_cursorLocked = locked;
    ApplyCursorLock();
}

void Script::ApplyCursorLock()
{
    HWND window = Render::GetWindowHandle();
    // Open menus need the mouse, the lock comes back when they close
    // Not while the game's input is off (it plays in the editor's viewport panel and another panel has focus)
    const bool shouldLock = s_cursorLocked && !UIManager::GetInstance()->WantsCursor() && window != nullptr && GetForegroundWindow() == window &&
        InputManager::GetInstance()->IsEnabled();

    if (shouldLock)
    {
        RECT clientRect{};
        GetClientRect(window, &clientRect);
        POINT center{ (clientRect.right - clientRect.left) / 2, (clientRect.bottom - clientRect.top) / 2 };
        ClientToScreen(window, &center);
        RECT clip{ center.x, center.y, center.x + 1, center.y + 1 };
        ClipCursor(&clip);
        s_cursorClipped = true;
        if (!s_cursorHidden)
        {
            while (ShowCursor(FALSE) >= 0) {}
            s_cursorHidden = true;
        }
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouse;
    }
    else
    {
        if (s_cursorClipped)
        {
            ClipCursor(nullptr);
            s_cursorClipped = false;
        }
        if (s_cursorHidden)
        {
            while (ShowCursor(TRUE) < 0) {}
            s_cursorHidden = false;
        }
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }
}

void Script::DrawLine(const Math::Vector3& start, const Math::Vector3& end)
{
    return Render::DrawLine(start,end);
}

GameObject* Script::CreateGameObject(const std::string& name)
{
    return ObjectManager::GetInstance()->CreateObject(name, true);
}

GameObject* Script::SpawnPrefab(const std::string& name)
{
    auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>(name + IOManager::GetResourceData<ResourceType::Prefab>().SpectralExtension);
    if (!prefab || !prefab->GetPrefabRoot())
    {
        Logger::Error(std::string("Could not find prefab with name: ") + name);
        return nullptr;
    }
    auto prefabObject = prefab->GetPrefabRoot();
    auto duplicateGameObject = ObjectManager::GetInstance()->CreateObject(prefabObject->GetName(), true);
    DuplicateGameObject(duplicateGameObject, prefabObject);
    // Linked like a placed instance, so the editor can apply changes made to it while playing to the prefab
    duplicateGameObject->SetPrefab(prefab);
    StartGameObject(duplicateGameObject);
    return duplicateGameObject;
}

GameObject* Script::SpawnPrefabAt(const std::string& name, const Math::Vector3& position, float yaw)
{
    auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>(name + IOManager::GetResourceData<ResourceType::Prefab>().SpectralExtension);
    if (!prefab || !prefab->GetPrefabRoot())
    {
        Logger::Error(std::string("Could not find prefab with name: ") + name);
        return nullptr;
    }
    auto prefabObject = prefab->GetPrefabRoot();
    auto duplicateGameObject = ObjectManager::GetInstance()->CreateObject(prefabObject->GetName(), true);
    DuplicateGameObject(duplicateGameObject, prefabObject);
    duplicateGameObject->SetPrefab(prefab);

    // Place the root before starting so physics actors are created at the right spot
    Math::Matrix matrix = Math::Matrix::MakeScale(prefabObject->GetWorldMatrix().GetScale()) * Math::Matrix::MakeRotationY(yaw);
    matrix.SetPosition(position);
    duplicateGameObject->SetWorldMatrix(matrix);

    StartGameObject(duplicateGameObject);
    return duplicateGameObject;
}

void Script::StartGameObject(GameObject* gameObject)
{
    for (auto* child : gameObject->GetChildren())
    {
        StartGameObject(child);
    }

    const auto components = gameObject->GetComponents();
    for (const auto& component : components)
    {
        component->Start();
    }
}

void Script::DuplicateGameObject(GameObject* duplicate, GameObject* source)
{
    for (auto* child : source->GetChildren())
    {
        // Runtime duplicates must be cleaned up when the simulation resets, not just the root
        GameObject* duplicateGameObject = ObjectManager::GetInstance()->CreateObject(child->GetName(), true);
        duplicateGameObject->SetParent(duplicate);
        duplicateGameObject->SetParentBone(child->GetParentBone());
        DuplicateGameObject(duplicateGameObject, child);
    }
    for (const auto& component : source->GetComponents())
    {
        auto comp = ComponentFactory::CreateComponent(duplicate, component->GetComponentType(), component);
        if (comp)
        {
            duplicate->AddComponent(comp);
        }
    }

    duplicate->SetWorldMatrixNoUpdate(source->GetWorldMatrix());
    duplicate->SetLocalMatrixNoUpdate(source->GetLocalMatrix());
    if (duplicate->GetParent())
    {
        duplicate->SetParentBone(source->GetParentBone(), true);
        duplicate->SetLocalMatrixNoUpdate(source->GetLocalMatrix());
    }
}


GameObject* Script::GetGameObjectWithName(const std::string& name)
{
    return ObjectManager::GetInstance()->FindGameObject(name);
}

namespace
{
    // Copies a value from one script's Lua state into another's. Values are copied, engine objects (GameObject,
    // components) are passed as the same object. Tables are copied deeply (keys too, shared and cyclic tables stay
    // shared and cyclic), their metatables are not. Functions, coroutines and other userdata can't cross, they
    // become nil and the bool is set
    // A Lua value for a shader parameter: a number (every component), a Vector3 (w = 1), or a table {x, y, z, w},
    // {r, g, b, a} or {1, 0, 0, 1} (missing components 0, w 1)
    sol::optional<Math::Vector4> ToShaderValue(const sol::object& value)
    {
        if (value.is<double>())
        {
            const float v = static_cast<float>(value.as<double>());
            return Math::Vector4(v, v, v, v);
        }
        if (value.is<Math::Vector3>())
        {
            const Math::Vector3 v = value.as<Math::Vector3>();
            return Math::Vector4(v.x, v.y, v.z, 1.0f);
        }
        if (value.is<sol::table>())
        {
            const sol::table table = value.as<sol::table>();
            Math::Vector4 result(0.0f, 0.0f, 0.0f, 1.0f);
            const char* names[4][2] = { { "x", "r" }, { "y", "g" }, { "z", "b" }, { "w", "a" } };
            for (int i = 0; i < 4; i++)
            {
                sol::object component = table[i + 1];
                if (!component.is<double>()) component = table[names[i][0]];
                if (!component.is<double>()) component = table[names[i][1]];
                if (component.is<double>())
                {
                    (&result.x)[i] = static_cast<float>(component.as<double>());
                }
            }
            return result;
        }
        return sol::nullopt;
    }

    // A shader parameter's value for Lua, shaped like the parameter: float = number, float2 / float3 = Vector3,
    // float4 = table {x, y, z, w}. nil when neither the shader nor the material has it
    sol::object GetShaderValue(sol::this_state state, const std::shared_ptr<DefaultMaterial>& material, const std::string& name)
    {
        if (!material)
        {
            return sol::make_object(state, sol::lua_nil);
        }
        const Shader::Parameter* parameter = material->GetShader() ? material->GetShader()->FindParameter(name) : nullptr;
        Math::Vector4 value;
        int components = 4;
        if (parameter)
        {
            value = material->GetShaderParameter(*parameter);
            components = parameter->Components;
        }
        else if (!material->FindShaderParameter(name, value))
        {
            return sol::make_object(state, sol::lua_nil);
        }
        if (components == 1)
        {
            return sol::make_object(state, value.x);
        }
        if (components < 4)
        {
            return sol::make_object(state, Math::Vector3(value.x, value.y, components == 3 ? value.z : 0.0f));
        }
        sol::state_view lua(state);
        return sol::make_object(state, lua.create_table_with("x", value.x, "y", value.y, "z", value.z, "w", value.w));
    }

    void SetShaderValue(const std::shared_ptr<DefaultMaterial>& material, const std::string& name, const sol::object& value)
    {
        const sol::optional<Math::Vector4> shaderValue = ToShaderValue(value);
        if (!shaderValue)
        {
            Logger::Error("SetShaderValue({}): the value has to be a number, a Vector3 or a table of numbers", name);
            return;
        }
        DefaultMaterial::SetRuntimeShaderParameter(material, name, *shaderValue);
    }

    // A texture file name (any texture in the project), or nil to clear the slot
    void SetShaderTexture(const std::shared_ptr<DefaultMaterial>& material, const std::string& name, const sol::object& texture)
    {
        std::shared_ptr<Texture> resource;
        if (texture.is<std::string>() && !texture.as<std::string>().empty())
        {
            resource = ResourceManager::GetInstance()->GetResource<Texture>(texture.as<std::string>(), true);
            if (!resource)
            {
                Logger::Error("SetShaderTexture({}): no texture named {} in the project", name, texture.as<std::string>());
                return;
            }
        }
        DefaultMaterial::SetRuntimeShaderTexture(material, name, resource);
    }

    // The object's materials Lua changes: its own copies (made on the first change), one slot (1 = first) or all
    std::vector<std::shared_ptr<DefaultMaterial>> ObjectMaterials(MeshComponent& mesh, sol::optional<int> slot)
    {
        mesh.MakeMaterialsUnique();
        std::vector<std::shared_ptr<DefaultMaterial>> materials = mesh.GetDrawnMaterials();
        if (slot)
        {
            if (*slot < 1 || *slot > static_cast<int>(materials.size()))
            {
                Logger::Error("Material slot {} doesn't exist, the mesh has {}", *slot, materials.size());
                return {};
            }
            return { materials[*slot - 1] };
        }
        return materials;
    }

    template<typename T>
    bool CopyPointer(const sol::object& value, lua_State* target, sol::object& copy)
    {
        if (!value.is<T*>())
        {
            return false;
        }
        copy = sol::make_object(target, value.as<T*>());
        return true;
    }

    template<typename T>
    bool CopyValue(const sol::object& value, lua_State* target, sol::object& copy)
    {
        if (!value.is<T>())
        {
            return false;
        }
        copy = sol::make_object(target, value.as<T>());
        return true;
    }

    sol::object CopyToState(const sol::object& value, lua_State* target, std::unordered_map<const void*, sol::table>& tables, bool& lost)
    {
        if (!value.valid())
        {
            return sol::object();
        }
        switch (value.get_type())
        {
        case sol::type::boolean:
            return sol::make_object(target, value.as<bool>());
        case sol::type::number:
            return sol::make_object(target, value.as<double>());
        case sol::type::string:
            return sol::make_object(target, value.as<std::string>());
        case sol::type::table:
        {
            const sol::table source = value.as<sol::table>();
            if (auto it = tables.find(source.pointer()); it != tables.end())
            {
                return it->second;
            }
            sol::table copy(target, sol::create);
            tables.emplace(source.pointer(), copy);
            for (const auto& entry : source)
            {
                sol::object key = CopyToState(entry.first, target, tables, lost);
                if (key.valid())
                {
                    copy.raw_set(key, CopyToState(entry.second, target, tables, lost));
                }
            }
            return copy;
        }
        case sol::type::userdata:
        {
            sol::object copy;
            if (CopyPointer<GameObject>(value, target, copy) ||
                CopyPointer<MeshComponent>(value, target, copy) ||
                CopyPointer<AnimatorComponent>(value, target, copy) ||
                CopyPointer<RigidbodyComponent>(value, target, copy) ||
                CopyPointer<CharacterControllerComponent>(value, target, copy) ||
                CopyPointer<AudioSourceComponent>(value, target, copy) ||
                CopyPointer<LightComponent>(value, target, copy) ||
                CopyPointer<EffectComponent>(value, target, copy) ||
                CopyPointer<NavmeshActorComponent>(value, target, copy) ||
                CopyPointer<RagdollComponent>(value, target, copy) ||
                CopyPointer<ArmIKComponent>(value, target, copy) ||
                CopyPointer<VehicleComponent>(value, target, copy) ||
                CopyPointer<GrabbableComponent>(value, target, copy) ||
                CopyPointer<GrabberComponent>(value, target, copy) ||
                CopyPointer<RopeComponent>(value, target, copy) ||
                CopyPointer<TerrainComponent>(value, target, copy) ||
                CopyValue<Math::Vector3>(value, target, copy) ||
                CopyValue<Math::Vector2>(value, target, copy) ||
                CopyValue<Math::Matrix>(value, target, copy) ||
                CopyValue<Physics::RaycastHit>(value, target, copy) ||
                CopyValue<std::shared_ptr<DefaultMaterial>>(value, target, copy))
            {
                return copy;
            }
            lost = true;
            return sol::object();
        }
        case sol::type::lua_nil:
        case sol::type::none:
            return sol::object();
        default:
            lost = true;
            return sol::object();
        }
    }
}

sol::object Script::SendMessageToObject(lua_State* caller, GameObject* target, const std::string& name, const sol::object& value, GameObject* sender)
{
    if (!ObjectManager::GetInstance()->IsAlive(target) || !target->IsActive())
    {
        return sol::make_object(caller, 0.0);
    }
    // Number answers of several scripts add up (damage dealt...), anything else: the first script's answer
    double sum = 0.0;
    sol::object answer;
    bool hasAnswer = false;
    const auto components = target->GetComponents();
    for (const auto& component : components)
    {
        auto scriptComponent = component->Is<ScriptComponent>();
        std::shared_ptr<Script> script = scriptComponent ? scriptComponent->GetScript() : nullptr;
        if (!script)
        {
            continue;
        }
        // Each script gets its own copy of what was sent. Nothing sent arrives as 0, like before anything else could
        // be sent
        lua_State* receiver = script->m_lua.lua_state();
        std::unordered_map<const void*, sol::table> tables;
        bool lostArgument = false;
        sol::object valueCopy = CopyToState(value, receiver, tables, lostArgument);
        if (!value.valid() || value.get_type() == sol::type::lua_nil || value.get_type() == sol::type::none)
        {
            valueCopy = sol::make_object(receiver, 0.0);
        }
        if (lostArgument)
        {
            static std::unordered_set<std::string> warnedArguments;
            if (warnedArguments.insert(name).second)
            {
                Logger::Warning("SendMessage(\"{}\"): a function or another value that can't be sent to another script arrives as nil", name);
            }
        }
        const sol::object result = script->CallOnMessage(name, valueCopy, sender);
        if (!result.valid())
        {
            continue;
        }
        if (result.get_type() == sol::type::number)
        {
            sum += result.as<double>();
        }
        else if (!hasAnswer)
        {
            std::unordered_map<const void*, sol::table> tables;
            bool lost = false;
            answer = CopyToState(result, caller, tables, lost);
            hasAnswer = answer.valid();
            if (lost)
            {
                static std::unordered_set<std::string> warned;
                if (warned.insert(script->GetFilename() + name).second)
                {
                    Logger::Warning("{}: OnMessage(\"{}\") returned a function or another value that can't be sent to another script, it arrives as nil", script->GetFilename(), name);
                }
            }
        }
    }
    return hasAnswer ? answer : sol::make_object(caller, sum);
}

void Script::PlaySoundAt(const std::string& soundName, const Math::Vector3& position, float volume, bool localize)
{
    if (s_missingSounds.count(soundName))
    {
        return;
    }
    auto clip = ResourceManager::GetInstance()->GetResource<AudioSource>(soundName, true);
    if (!clip)
    {
        Logger::Error("Could not find sound: {}", soundName);
        s_missingSounds.insert(soundName);
        return;
    }

    const float now = TimeManager::GetLifeTime();
    SoundEmitter* emitter = nullptr;
    SoundEmitter* oldest = nullptr;
    size_t emittersForClip = 0;
    for (auto& candidate : s_soundPool)
    {
        if (candidate.Clip != soundName || !ObjectManager::GetInstance()->IsAlive(candidate.Object) || !candidate.Object->IsActive())
        {
            continue;
        }
        emittersForClip++;
        if (!candidate.Audio->IsPlaying())
        {
            emitter = &candidate;
            break;
        }
        if (oldest == nullptr || candidate.LastPlayTime < oldest->LastPlayTime)
        {
            oldest = &candidate;
        }
    }

    if (emitter == nullptr && emittersForClip < MaxEmittersPerClip)
    {
        // Emitters never change clip, that way the audio thread never sees the audio source change
        GameObject* object = ObjectManager::GetInstance()->CreateObject("__SoundEmitter", true);
        auto component = std::static_pointer_cast<AudioSourceComponent>(ComponentFactory::CreateComponent(object, Component::Type::AudioSource, nullptr, false));
        component->SetAudioSource(clip);
        object->AddComponent(component);
        ObjectManager::GetInstance()->RegisterComponent(component);
        s_soundPool.push_back(SoundEmitter{ soundName, object, component, now });
        emitter = &s_soundPool.back();
    }
    else if (emitter == nullptr)
    {
        emitter = oldest;
    }

    if (emitter == nullptr)
    {
        return;
    }

    emitter->Audio->StopAudio();
    AudioSource::Settings settings;
    settings.Volume = std::clamp(volume, 0.0f, 4.0f);
    settings.Localize = localize;
    settings.Looping = false;
    settings.PlayOnStart = false;
    settings.MinDistance = 3.0f;
    settings.MaxDistance = 70.0f;
    settings.Rolloff = 1.5f;
    emitter->Audio->SetSettings(settings);
    emitter->Object->SetPosition(position);
    emitter->LastPlayTime = now;
    emitter->Audio->PlayAudio();
}

void Script::ReloadScript()
{
    const auto filepath = GetScriptFile();
    try {
        auto result = m_lua.safe_script_file(filepath.string(), sol::script_pass_on_error);
        if (!result.valid())
        {
            sol::error err = result;
            Logger::Error("Error loading script " + m_filename + ": " + std::string(err.what()));
        }
    }
    catch (const sol::error& e) {
        Logger::Error("Error reloading script: " + std::string(e.what()));
    }
}

void Script::SetBindings()
{
    try {

        for (int i = 0; i < static_cast<int>(sol::lib::count); i++)
        {
            m_lua.open_libraries(static_cast<sol::lib>(i));
        }

        m_lua.new_usertype<GameObject>("GameObject",
            "GetCharacterControllerComponent", &GameObject::GetCharacterControllerComponent,
            "GetAudioSourceComponent", &GameObject::GetAudioSourceComponent,
            "GetNavmeshActorComponent", &GameObject::GetNavmeshActorComponent,
            "GetRigidbodyComponent", &GameObject::GetRigidbodyComponent,
            "GetMeshComponent", &GameObject::GetMeshComponent,
            "GetAnimatorComponent", &GameObject::GetAnimatorComponent,
            "GetRagdollComponent", &GameObject::GetRagdollComponent,
            "GetArmIKComponent", &GameObject::GetArmIKComponent,
            "GetVehicleComponent", &GameObject::GetVehicleComponent,
            "GetGrabbableComponent", &GameObject::GetGrabbableComponent,
            "GetCompoundBodyComponent", [](GameObject& self) -> CompoundBodyComponent* { return self.GetComponentOfType<CompoundBodyComponent>().get(); },
            "GetGrabberComponent", &GameObject::GetGrabberComponent,
            "GetRopeComponent", [](GameObject& self) { return self.GetComponentOfType<RopeComponent>().get(); },
            "GetLightComponent", &GameObject::GetLightComponent,
            "GetTerrainComponent", [](GameObject& self) { return self.GetComponentOfType<TerrainComponent>().get(); },
            "GetEffectComponent", [](GameObject& self) { return self.GetComponentOfType<EffectComponent>().get(); },
            "GetParticleComponent", [](GameObject& self) { return self.GetComponentOfType<EffectComponent>().get(); },
            // Transforms are returned by value, a reference would be invalid after the object is destroyed
            "GetTransform", [](GameObject& self) { return Math::Matrix(self.GetWorldMatrix()); },
            "SetTransform", [](GameObject& self, const Math::Matrix& matrix) { self.SetWorldMatrix(matrix); self.SyncPhysicsActors(); },
            "GetPosition", [](GameObject& self) { return Math::Vector3(self.GetPosition()); },
            "GetLocalPosition", [](GameObject& self) { return Math::Vector3(self.GetLocalPosition()); },
            "SetPosition", &GameObject::SetPosition,
            "SetLocalPosition", &GameObject::SetLocalPosition,
            "GetRotation", &GameObject::GetRotation,
            "GetLocalRotation", &GameObject::GetLocalRotation,
            "SetRotation", &GameObject::SetRotation,
            "SetLocalRotation", &GameObject::SetLocalRotation,
            "Rotate", &GameObject::Rotate,
            "GetScale", &GameObject::GetScale,
            "SetScale", &GameObject::SetScale,
            "GetFront", &GameObject::GetFront,
            "GetLeft", &GameObject::GetLeft,
            "GetUp", &GameObject::GetUp,
            "GetName", [](GameObject& self) { return self.GetName(); },
            "SetName", &GameObject::SetName,
            "GetId", [](GameObject& self) { return static_cast<double>(self.GetId() % 9007199254740992ull); },
            "GetParent", &GameObject::GetParent,
            // nil unparents. The object keeps where it is in the world, unless keepWorldPosition is false: then it
            // keeps its local transform and moves with the new parent (attaching a weapon to a hand)
            "SetParent", [](GameObject& self, GameObject* parent, sol::optional<bool> keepWorldPosition) -> bool
            {
                if (parent == &self || (parent && parent->HasGameObjectInParentHierarchy(&self)))
                {
                    Logger::Warning("{} can't be parented to {}, it is that object or one of its parents", self.GetName(), parent->GetName());
                    return false;
                }
                if (parent != self.GetParent())
                {
                    const Math::Matrix local = self.GetLocalMatrix();
                    self.SetParent(parent);
                    if (!keepWorldPosition.value_or(true))
                    {
                        self.SetLocalMatrix(local);
                    }
                    self.SyncPhysicsActors();
                }
                return true;
            },
            "Unparent", [](GameObject& self)
            {
                if (self.GetParent())
                {
                    self.SetParent(nullptr);
                    self.SyncPhysicsActors();
                }
            },
            "GetParentBone", [](GameObject& self) { return self.GetParentBone(); },
            "SetParentBone", [](GameObject& self, const std::string& bone) { self.SetParentBone(bone); },
            "GetRoot", &GameObject::GetRootGameObject,
            "GetChildren", [](GameObject& self) { return sol::as_table(self.GetChildren()); },
            // On / off switch of the object and everything under it (groups: load zones). Put back when play stops
            "SetEnabled", &GameObject::SetEnabled,
            "IsEnabled", &GameObject::IsEnabled,
            "IsEnabledInHierarchy", &GameObject::IsEnabledInHierarchy,
            "IsGroup", &GameObject::IsGroup,
            "FindChild", [](GameObject& self, const std::string& name) -> GameObject*
            {
                for (auto* child : self.GetChildren())
                {
                    if (child->GetName() == name) return child;
                }
                return nullptr;
            },
            // Any descendant with the name. Breadth first, so the match closest to the object wins
            "FindChildRecursive", [](GameObject& self, const std::string& name) -> GameObject*
            {
                std::vector<GameObject*> level = self.GetChildren();
                while (!level.empty())
                {
                    std::vector<GameObject*> next;
                    for (auto* child : level)
                    {
                        if (child->GetName() == name) return child;
                        const std::vector<GameObject*> children = child->GetChildren();
                        next.insert(next.end(), children.begin(), children.end());
                    }
                    level.swap(next);
                }
                return nullptr;
            }
        );

        m_lua.new_usertype<CharacterControllerComponent>("CharacterControllerComponent",
            "Move", &CharacterControllerComponent::Move,
            "IsOnGround", &CharacterControllerComponent::IsOnGround,
            "HitCeiling", &CharacterControllerComponent::HitCeiling,
            "Teleport", &CharacterControllerComponent::Teleport,
            "SetPushStrength", &CharacterControllerComponent::SetPushStrength,
            "GetHeight", &CharacterControllerComponent::GetHeight,
            "SetHeight", &CharacterControllerComponent::SetHeight,
            "GetVelocity", &CharacterControllerComponent::GetVelocity,
            "SetCollisionEnabled", &CharacterControllerComponent::SetCollisionEnabled,
            "IsCollisionEnabled", &CharacterControllerComponent::IsCollisionEnabled
        );

        m_lua.new_usertype<AudioSourceComponent>("AudioSourceComponent",
            "PlayAudio", &AudioSourceComponent::PlayAudio,
            "Play", &AudioSourceComponent::PlayAudio,
            "Stop", &AudioSourceComponent::StopAudio,
            "IsPlaying", &AudioSourceComponent::IsPlaying,
            "SetVolume", &AudioSourceComponent::SetVolume,
            "GetVolume", &AudioSourceComponent::GetVolume,
            "SetPitch", &AudioSourceComponent::SetPitch,
            "GetPitch", &AudioSourceComponent::GetPitch,
            "SetLooping", &AudioSourceComponent::SetLooping
        );

        m_lua.new_usertype<AnimatorComponent>("AnimatorComponent",
            "Play", [](AnimatorComponent& self, const std::string& clip, sol::optional<bool> restart) { return self.Play(clip, restart.value_or(false)); },
            "CrossFade", [](AnimatorComponent& self, const std::string& clip, float seconds, sol::optional<bool> restart) { return self.CrossFade(clip, seconds, restart.value_or(false)); },
            "Restart", &AnimatorComponent::Restart,
            "Stop", &AnimatorComponent::Stop,
            "IsPlaying", &AnimatorComponent::IsPlaying,
            "IsFinished", &AnimatorComponent::IsFinished,
            "IsLayerClipFinished", &AnimatorComponent::IsLayerClipFinished,
            "GetCurrentAnimation", &AnimatorComponent::GetCurrentClipName,
            "SetSpeed", &AnimatorComponent::SetSpeed,
            "GetSpeed", &AnimatorComponent::GetSpeed,
            "SetLooping", &AnimatorComponent::SetLooping,
            "IsLooping", &AnimatorComponent::IsLooping,
            "SetTime", &AnimatorComponent::SetTime,
            "GetTime", &AnimatorComponent::GetTime,
            "GetDuration", &AnimatorComponent::GetDuration,
            "AddToBlendSpace", [](AnimatorComponent& self, const std::string& blendSpace, const std::string& clip, float x, sol::optional<float> y)
            {
                return self.AddToBlendSpace(blendSpace, clip, x, y ? std::optional<float>(*y) : std::nullopt);
            },
            "SetBlendSpaceValue", [](AnimatorComponent& self, const std::string& blendSpace, float x, sol::optional<float> y)
            {
                return self.SetBlendSpaceValue(blendSpace, x, y ? std::optional<float>(*y) : std::nullopt);
            },
            "SetBlendSpaceMode", &AnimatorComponent::SetBlendSpaceMode,
            "PlayBlendSpace", [](AnimatorComponent& self, const std::string& blendSpace, sol::optional<float> fadeSeconds) { return self.PlayBlendSpace(blendSpace, fadeSeconds.value_or(0.0f)); },
            "AddHitReaction", &AnimatorComponent::AddHitReaction,
            "PlayLayer", [](AnimatorComponent& self, const std::string& layer, const std::string& source, sol::optional<sol::table> table)
            {
                AnimatorComponent::LayerOptions options;
                if (table)
                {
                    options.Weight = (*table)["weight"].get_or(options.Weight);
                    options.FadeSeconds = (*table)["fade"].get_or(options.FadeSeconds);
                    options.Additive = (*table)["additive"].get_or(options.Additive);
                    options.Reference = (*table)["reference"].get_or(std::string());
                    options.MaskBone = (*table)["mask"].get_or(std::string());
                    options.Speed = (*table)["speed"].get_or(options.Speed);
                    options.Restart = (*table)["restart"].get_or(options.Restart);
                    sol::optional<float> time = (*table)["time"];
                    if (time)
                    {
                        options.NormalizedTime = *time;
                    }
                }
                return self.PlayLayer(layer, source, options);
            },
            "StopLayer", [](AnimatorComponent& self, const std::string& layer, sol::optional<float> fadeSeconds) { self.StopLayer(layer, fadeSeconds.value_or(0.0f)); },
            "HasLayer", &AnimatorComponent::HasLayer,
            "SetLayerWeight", [](AnimatorComponent& self, const std::string& layer, float weight, sol::optional<float> fadeSeconds) { self.SetLayerWeight(layer, weight, fadeSeconds.value_or(0.0f)); },
            "GetLayerWeight", &AnimatorComponent::GetLayerWeight,
            "SetLayerSpeed", &AnimatorComponent::SetLayerSpeed,
            "SetLayerTime", &AnimatorComponent::SetLayerNormalizedTime,
            "GetLayerTime", &AnimatorComponent::GetLayerNormalizedTime
        );

        m_lua.new_usertype<RigidbodyComponent>("RigidbodyComponent",
            "AddForce", &RigidbodyComponent::AddForce,
            "AddImpulse", &RigidbodyComponent::AddImpulse
        );

        // A material asset (GetMaterial) or an object's own copy (MeshComponent:GetMaterial after SetShaderValue).
        // Changes to an asset show on every object using it and are undone when the game stops
        m_lua.new_usertype<DefaultMaterial>("Material", sol::no_constructor,
            "GetName", [](const std::shared_ptr<DefaultMaterial>& self) { return self->GetFilename(); },
            "IsInstance", [](const std::shared_ptr<DefaultMaterial>& self) { return self->IsInstance(); },
            "GetShaderName", [](const std::shared_ptr<DefaultMaterial>& self) { return self->GetShader() ? self->GetShader()->GetFilename() : std::string(); },
            "SetShaderValue", [](const std::shared_ptr<DefaultMaterial>& self, const std::string& name, const sol::object& value) { SetShaderValue(self, name, value); },
            "GetShaderValue", [](sol::this_state state, const std::shared_ptr<DefaultMaterial>& self, const std::string& name) { return GetShaderValue(state, self, name); },
            "SetShaderTexture", [](const std::shared_ptr<DefaultMaterial>& self, const std::string& name, const sol::object& texture) { SetShaderTexture(self, name, texture); }
        );

        m_lua.new_usertype<MeshComponent>("MeshComponent",
            "IsDynamic", &MeshComponent::IsDynamic,
            "IsKinematic", &MeshComponent::IsKinematic,
            "SetKinematic", &MeshComponent::SetKinematic,
            "AddForce", &MeshComponent::AddForce,
            "AddImpulse", &MeshComponent::AddImpulse,
            "AddImpulseAtPosition", &MeshComponent::AddImpulseAtPosition,
            "AddTorqueImpulse", &MeshComponent::AddTorqueImpulse,
            "SetVelocity", &MeshComponent::SetLinearVelocity,
            "GetVelocity", &MeshComponent::GetLinearVelocity,
            "SetAngularVelocity", &MeshComponent::SetAngularVelocity,
            "GetAngularVelocity", &MeshComponent::GetAngularVelocity,
            "GetMass", &MeshComponent::GetMass,
            "SetMass", &MeshComponent::SetMass,
            "SetGravityEnabled", &MeshComponent::SetGravityEnabled,
            "SetLinearDamping", &MeshComponent::SetLinearDamping,
            "SetAngularDamping", &MeshComponent::SetAngularDamping,
            "WakeUp", &MeshComponent::WakeUp,
            "IsVisible", &MeshComponent::IsVisible,
            "SetVisible", &MeshComponent::SetVisible,
            "SetMaterial", &MeshComponent::SetMaterialOverride,
            // Shader values and textures for this object only: it draws with its own copies of its materials from the
            // first call (other objects with the same material keep theirs). slot = 1.. one material slot, nil = all
            "SetShaderValue", [](MeshComponent& self, const std::string& name, const sol::object& value, sol::optional<int> slot)
            {
                for (const auto& material : ObjectMaterials(self, slot))
                {
                    SetShaderValue(material, name, value);
                }
            },
            "SetShaderTexture", [](MeshComponent& self, const std::string& name, const sol::object& texture, sol::optional<int> slot)
            {
                for (const auto& material : ObjectMaterials(self, slot))
                {
                    SetShaderTexture(material, name, texture);
                }
            },
            "GetShaderValue", [](sol::this_state state, MeshComponent& self, const std::string& name, sol::optional<int> slot)
            {
                const auto materials = self.GetDrawnMaterials();
                const int index = slot.value_or(1) - 1;
                return GetShaderValue(state, index >= 0 && index < static_cast<int>(materials.size()) ? materials[index] : nullptr, name);
            },
            // What the object draws with in a slot (1 = first): the asset, or its own copy after SetShaderValue
            "GetMaterial", [](MeshComponent& self, sol::optional<int> slot) -> std::shared_ptr<DefaultMaterial>
            {
                const auto materials = self.GetDrawnMaterials();
                const int index = slot.value_or(1) - 1;
                return index >= 0 && index < static_cast<int>(materials.size()) ? materials[index] : nullptr;
            },
            "GetMaterialCount", [](MeshComponent& self) { return static_cast<int>(self.GetDrawnMaterials().size()); },
            // World transform of a bone in the current pose, nil when the model has no bone with that name
            "GetBoneTransform", [](MeshComponent& self, const std::string& bone) -> sol::optional<Math::Matrix>
            {
                Math::Matrix boneMatrix;
                if (!self.GetBoneModelMatrix(bone, boneMatrix))
                {
                    return sol::nullopt;
                }
                return Math::Matrix(boneMatrix * self.GetOwner()->GetWorldMatrix());
            },
            "SetBoneOffset", &MeshComponent::SetBoneOffset,
            "ResetBoneOffset", &MeshComponent::ResetBoneOffset,
            "ResetBoneOffsets", &MeshComponent::ResetBoneOffsets
        );

        m_lua.new_usertype<LightComponent>("LightComponent",
            "SetColor", &LightComponent::SetColor,
            "SetAttenuation", &LightComponent::SetAttenuation,
            "GetAttenuation", &LightComponent::GetAttenuation,
            "SetEnabled", &LightComponent::SetEnabled,
            "IsEnabled", &LightComponent::IsEnabled,
            "SetConeAngles", &LightComponent::SetConeAngles,
            "GetInnerConeAngle", &LightComponent::GetInnerConeAngle,
            "GetOuterConeAngle", &LightComponent::GetOuterConeAngle,
            "SetCastShadows", &LightComponent::SetCastShadows,
            "GetCastShadows", &LightComponent::GetCastShadows
        );

        // Parameters set here are put back when play stops (EffectComponent::Reset)
        m_lua.new_usertype<EffectComponent>("EffectComponent",
            "Play", &EffectComponent::Play,
            "Stop", &EffectComponent::Stop,
            "Clear", &EffectComponent::Clear,
            "Restart", &EffectComponent::Restart,
            "Emit", &EffectComponent::Emit,
            "IsPlaying", &EffectComponent::IsPlaying,
            "IsAlive", &EffectComponent::IsAlive,
            "GetParticleCount", &EffectComponent::GetParticleCount,
            "SetEffect", &EffectComponent::SetEffect,
            "GetEffect", [](EffectComponent& self) { return self.GetEffectName(); },
            "SetFloat", [](EffectComponent& self, const std::string& name, float value) { self.SetParameter(name, Math::Vector4(value, value, value, value)); },
            "SetVector", [](EffectComponent& self, const std::string& name, const Math::Vector3& value) { self.SetParameter(name, Math::Vector4(value.x, value.y, value.z, 0.0f)); },
            "SetColor", [](EffectComponent& self, const std::string& name, float r, float g, float b, sol::optional<float> a) { self.SetParameter(name, Math::Vector4(r, g, b, a.value_or(1.0f))); },
            "GetFloat", [](EffectComponent& self, const std::string& name) { return self.GetParameter(name).x; },
            "SetEmitterEnabled", &EffectComponent::SetEmitterEnabled
        );

        m_lua.new_usertype<NavmeshActorComponent>("NavmeshActorComponent",
            "SetTarget", &NavmeshActorComponent::SetTarget,
            "HasTarget", &NavmeshActorComponent::HasTarget,
            "Stop", &NavmeshActorComponent::Stop,
            "SetMaxSpeed", &NavmeshActorComponent::SetMaxSpeed,
            "GetMaxSpeed", &NavmeshActorComponent::GetMaxSpeed,
            "GetVelocity", &NavmeshActorComponent::GetVelocity,
            "GetDistanceToTarget", &NavmeshActorComponent::GetDistanceToTarget,
            "SetLookTarget", &NavmeshActorComponent::SetLookTarget,
            "ClearLookTarget", &NavmeshActorComponent::ClearLookTarget,
            "SetEnabled", &NavmeshActorComponent::SetEnabled,
            "IsEnabled", &NavmeshActorComponent::IsEnabled,
            "SetTurnRate", &NavmeshActorComponent::SetTurnRate,
            "GetTurnRate", &NavmeshActorComponent::GetTurnRate
        );

        m_lua.new_usertype<RagdollComponent>("RagdollComponent",
            "Activate", [](RagdollComponent& self, sol::optional<Math::Vector3> impulse, sol::optional<Math::Vector3> position)
            {
                self.Activate(impulse.value_or(Math::Vector3()), position.value_or(Math::Vector3()));
            },
            "IsActive", &RagdollComponent::IsActive,
            "AddImpulse", &RagdollComponent::AddImpulse,
            "GetClosestBone", &RagdollComponent::GetClosestBone
        );

        m_lua.new_usertype<ArmIKComponent>("ArmIKComponent",
            "SetTarget", &ArmIKComponent::SetTarget,
            "SetTargetTransform", &ArmIKComponent::SetTargetTransform,
            "ClearTarget", &ArmIKComponent::ClearTarget,
            "SetTargetBone", [](ArmIKComponent& self, const std::string& arm, const std::string& bone, sol::optional<Math::Matrix> offset)
            {
                return self.SetTargetBone(arm, bone, offset.value_or(Math::Matrix()));
            },
            "SetWeight", [](ArmIKComponent& self, const std::string& arm, float weight, sol::optional<float> fadeSeconds) { return self.SetWeight(arm, weight, fadeSeconds.value_or(0.0f)); },
            "GetWeight", &ArmIKComponent::GetWeight,
            "SetPole", &ArmIKComponent::SetPole,
            "ClearPole", &ArmIKComponent::ClearPole
        );

        m_lua.new_usertype<VehicleComponent>("VehicleComponent", sol::no_constructor,
            "SetInput", [](VehicleComponent& self, float accelerate, float steer, sol::optional<float> handbrake) { self.SetInput(accelerate, steer, handbrake.value_or(0.0f)); },
            "SetThrottle", &VehicleComponent::SetThrottle,
            "SetBrake", &VehicleComponent::SetBrake,
            "SetSteer", &VehicleComponent::SetSteer,
            "SetHandbrake", &VehicleComponent::SetHandbrake,
            "SetGear", [](VehicleComponent& self, sol::object gear)
            {
                // "auto" or a number: -1 reverse, 0 neutral, 1.. forward
                if (gear.is<std::string>()) self.SetGear(1000);
                else if (gear.is<int>()) self.SetGear(gear.as<int>());
            },
            "GetSpeed", &VehicleComponent::GetSpeed,
            "GetVelocity", &VehicleComponent::GetVelocity,
            "GetRPM", &VehicleComponent::GetRPM,
            "GetGear", &VehicleComponent::GetGear,
            "GetWheelCount", &VehicleComponent::GetWheelCount,
            "IsWheelOnGround", [](VehicleComponent& self, int wheel) { return self.IsWheelOnGround(wheel - 1); },
            "IsOnGround", &VehicleComponent::IsOnGround,
            "Teleport", sol::overload(
                [](VehicleComponent& self, const Math::Matrix& transform) { self.Teleport(transform); },
                [](VehicleComponent& self, const Math::Vector3& position, sol::optional<float> yawDegrees)
                {
                    Math::Matrix transform = Math::Matrix::MakeRotationY(yawDegrees.value_or(0.0f) * 3.14159265f / 180.0f);
                    transform.SetPosition(position);
                    self.Teleport(transform);
                }),
            "AddImpulse", [](VehicleComponent& self, const Math::Vector3& impulse, sol::optional<Math::Vector3> position)
            {
                self.AddImpulse(impulse, position.value_or(self.GetOwner()->GetWorldMatrix().GetPosition()));
            }
        );

        // Picking up and carrying: a Grabber (on the camera) holds objects that have a Grabbable component
        m_lua.new_usertype<GrabberComponent>("GrabberComponent", sol::no_constructor,
            "GetAimedObject", &GrabberComponent::GetAimedObject,
            "CanGrab", &GrabberComponent::CanGrab,
            "CanDrag", &GrabberComponent::CanDrag,
            "IsDragging", &GrabberComponent::IsDragging,
            "GetStrain", &GrabberComponent::GetStrain,
            "GetMoveSpeedFactor", &GrabberComponent::GetMoveSpeedFactor,
            "GetTimeSinceDragBreak", &GrabberComponent::GetTimeSinceDragBreak,
            "GetMaxMass", [](GrabberComponent& self) { return self.GetSettings().MaxMass; },
            "Grab", sol::overload(
                [](GrabberComponent& self) { return self.Grab(); },
                [](GrabberComponent& self, GameObject* object) { return self.Grab(object); }),
            "Release", &GrabberComponent::Release,
            "Throw", &GrabberComponent::Throw,
            "Rotate", &GrabberComponent::Rotate,
            "IsHolding", &GrabberComponent::IsHolding,
            "GetHeldObject", &GrabberComponent::GetHeldObject,
            "IsRotating", &GrabberComponent::IsRotating,
            "GetHoldDistance", &GrabberComponent::GetHoldDistance,
            "SetHoldDistance", &GrabberComponent::SetHoldDistance,
            "GetHoldPoint", &GrabberComponent::GetHoldPoint,
            "SetBuiltInControls", [](GrabberComponent& self, bool enabled) { self.GetSettings().BuiltInControls = enabled; },
            "GetBuiltInControls", [](GrabberComponent& self) { return self.GetSettings().BuiltInControls; }
        );
        // Ropes: tie and untie the ends while playing. No object / nil = the world; no point = where the end is now
        auto ropeAttach = [](int end)
        {
            return sol::overload(
                [end](RopeComponent& self) { self.Attach(end, nullptr, nullptr); },
                [end](RopeComponent& self, GameObject* object) { self.Attach(end, object, nullptr); },
                [end](RopeComponent& self, const Math::Vector3& point) { self.Attach(end, nullptr, &point); },
                [end](RopeComponent& self, GameObject* object, const Math::Vector3& point) { self.Attach(end, object, &point); });
        };
        m_lua.new_usertype<RopeComponent>("RopeComponent", sol::no_constructor,
            "AttachStart", ropeAttach(RopeComponent::HandleStart),
            "AttachEnd", ropeAttach(RopeComponent::HandleEnd),
            "DetachStart", [](RopeComponent& self) { self.Detach(RopeComponent::HandleStart); },
            "DetachEnd", [](RopeComponent& self) { self.Detach(RopeComponent::HandleEnd); },
            "IsStartAttached", [](RopeComponent& self) { return self.IsAttached(RopeComponent::HandleStart); },
            "IsEndAttached", [](RopeComponent& self) { return self.IsAttached(RopeComponent::HandleEnd); },
            "GetStartObject", [](RopeComponent& self) { return self.GetAttachedObject(RopeComponent::HandleStart); },
            "GetEndObject", [](RopeComponent& self) { return self.GetAttachedObject(RopeComponent::HandleEnd); },
            "GetStartPoint", [](RopeComponent& self) { return self.GetEndPoint(RopeComponent::HandleStart); },
            "GetEndPoint", [](RopeComponent& self) { return self.GetEndPoint(RopeComponent::HandleEnd); },
            "GetPoints", [](RopeComponent& self) { return sol::as_table(self.GetPoints()); },
            "IsSimulated", &RopeComponent::IsSimulated,
            "GetLength", &RopeComponent::GetCurrentLength,
            "Rebuild", &RopeComponent::Rebuild,
            // Settings: used when the rope is built (play start or Rebuild), Color right away
            "SetLength", [](RopeComponent& self, float length) { self.GetSettings().Length = std::max(length, 0.0f); },
            "SetSegments", [](RopeComponent& self, int segments) { self.GetSettings().Segments = std::clamp(segments, 2, 64); },
            "GetSegments", [](RopeComponent& self) { return self.GetSettings().Segments; },
            "SetRadius", [](RopeComponent& self, float radius) { self.GetSettings().Radius = std::max(radius, 0.001f); },
            "GetRadius", [](RopeComponent& self) { return self.GetSettings().Radius; },
            "SetDamping", [](RopeComponent& self, float damping) { self.GetSettings().Damping = std::max(damping, 0.0f); },
            "GetStretchedLength", &RopeComponent::GetStretchedLength,
            "SetElastic", [](RopeComponent& self, bool elastic) { self.GetSettings().Elastic = elastic; },
            "IsElastic", [](RopeComponent& self) { return self.GetSettings().Elastic; },
            "SetStiffness", [](RopeComponent& self, float stiffness) { self.GetSettings().Stiffness = std::max(stiffness, 1.0f); },
            "SetMaxStretch", [](RopeComponent& self, float share) { self.GetSettings().MaxStretch = std::max(share, 0.0f); },
            "SetStretchDamping", [](RopeComponent& self, float ratio) { self.GetSettings().StretchDamping = std::clamp(ratio, 0.0f, 2.0f); },
            "SetColor", [](RopeComponent& self, const Math::Vector3& color, sol::optional<float> alpha)
            {
                self.GetSettings().Color = Math::Vector4(color.x, color.y, color.z, alpha.value_or(1.0f));
            }
        );
        m_lua.new_usertype<CompoundBodyComponent>("CompoundBodyComponent", sol::no_constructor,
            "GetMass", &CompoundBodyComponent::GetMass,
            "GetPartCount", &CompoundBodyComponent::GetPartCount,
            "GetVelocity", &CompoundBodyComponent::GetLinearVelocity,
            "SetVelocity", &CompoundBodyComponent::SetLinearVelocity,
            "GetAngularVelocity", &CompoundBodyComponent::GetAngularVelocity,
            "AddImpulse", &CompoundBodyComponent::AddImpulse,
            "AddImpulseAtPosition", &CompoundBodyComponent::AddImpulseAtPosition
        );
        m_lua.new_usertype<GrabbableComponent>("GrabbableComponent", sol::no_constructor,
            "IsHeld", &GrabbableComponent::IsHeld,
            "GetHolder", [](GrabbableComponent& self) -> GameObject* { return self.GetHolder() ? self.GetHolder()->GetOwner() : nullptr; },
            "GetMass", &GrabbableComponent::GetMass
        );
        // The object a grabber is carrying (the first holding one), nil when nothing is carried
        // How much a player carrying or dragging something should slow down: the lowest of every grabber's factor
        m_lua.set_function("GetCarrySpeedFactor", []()
        {
            float factor = 1.0f;
            for (GrabberComponent* grabber : GrabberComponent::GetAll())
            {
                if (grabber->GetOwner()->IsActive())
                {
                    factor = std::min(factor, grabber->GetMoveSpeedFactor());
                }
            }
            return factor;
        });
        m_lua.set_function("GetHeldObject", []() -> GameObject*
        {
            for (GrabberComponent* grabber : GrabberComponent::GetAll()) if (GameObject* held = grabber->GetHeldObject()) return held;
            return nullptr;
        });
        m_lua.set_function("IsRotatingHeldObject", []()
        {
            for (GrabberComponent* grabber : GrabberComponent::GetAll()) if (grabber->IsHolding() && grabber->IsRotating()) return true;
            return false;
        });

        // Terrain queries in world space. Layers are 1-based like Lua tables, holes and points off the terrain give nil
        m_lua.new_usertype<TerrainComponent>("TerrainComponent", sol::no_constructor,
            "GetHeight", [](TerrainComponent& self, const Math::Vector3& position) -> sol::optional<float>
            {
                float height = 0.0f;
                if (self.GetHeightAt(position, height)) return height;
                return sol::nullopt;
            },
            "GetNormal", [](TerrainComponent& self, const Math::Vector3& position) { return self.GetNormalAt(position); },
            "GetLayer", [](TerrainComponent& self, const Math::Vector3& position) -> std::tuple<sol::optional<int>, sol::optional<std::string>>
            {
                const int layer = self.GetLayerAt(position);
                if (layer < 0) return { sol::nullopt, sol::nullopt };
                return { layer + 1, self.GetLayerName(layer) };
            },
            "GetLayerWeight", [](TerrainComponent& self, const Math::Vector3& position, int layer) { return self.GetLayerWeightAt(position, layer - 1); },
            "GetLayerName", [](TerrainComponent& self, int layer) { return self.GetLayerName(layer - 1); },
            "GetLayerCount", [](TerrainComponent& self) { return static_cast<int>(self.GetLayers().size()); },
            "IsHole", [](TerrainComponent& self, const Math::Vector3& position) { return self.IsHoleAt(position); },
            "Raycast", [](TerrainComponent& self, const Math::Vector3& origin, const Math::Vector3& direction, sol::optional<float> maxDistance) -> sol::optional<Math::Vector3>
            {
                float distance = 0.0f;
                const Math::Vector3 unit = direction.GetNormal();
                if (self.Raycast(origin, unit, maxDistance.value_or(10000.0f), distance)) return origin + unit * distance;
                return sol::nullopt;
            },
            "GetSize", [](TerrainComponent& self) { return self.GetTerrainSize(); }
        );

        m_lua.new_usertype<Math::Vector3>("Vector3",
            sol::call_constructor, sol::constructors<Math::Vector3(), Math::Vector3(float, float, float)>(),
            "x", &Math::Vector3::x,
            "y", &Math::Vector3::y,
            "z", &Math::Vector3::z,
            sol::meta_function::addition, sol::overload(
                [](const Math::Vector3& vec, const Math::Vector3& vec2) { return vec + vec2; },
                [](const Math::Vector3& vec, float scalar) { return vec + scalar; },
                [](float scalar, const Math::Vector3& vec) { return vec + scalar; }
            ),
            sol::meta_function::subtraction, sol::overload(
                [](const Math::Vector3& vec, const Math::Vector3& vec2) { return vec - vec2; },
                [](const Math::Vector3& vec, float scalar) { return vec - scalar; },
                [](float scalar, const Math::Vector3& vec) { return scalar - vec; }
            ),
            sol::meta_function::unary_minus, [](const Math::Vector3& vec) { return -vec; },
            sol::meta_function::division, sol::overload(
                [](const Math::Vector3& vec, const Math::Vector3& vec2) { return vec / vec2; },
                [](const Math::Vector3& vec, float scalar) { return vec / scalar; },
                [](float scalar, const Math::Vector3& vec) { return scalar / vec; }
            ),
            sol::meta_function::multiplication, sol::overload(
                [](const Math::Vector3& vec, const Math::Vector3& vec2) { return vec * vec2; },
                [](const Math::Vector3& vec, float scalar) { return vec * scalar; },
                [](float scalar, const Math::Vector3& vec) { return vec * scalar; }
            ),
            sol::meta_function::to_string, [](const Math::Vector3& vec)
            {
                char buffer[96];
                sprintf_s(buffer, "(%.2f, %.2f, %.2f)", vec.x, vec.y, vec.z);
                return std::string(buffer);
            },

            "Dot", &Math::Vector3::Dot,
            "Cross", &Math::Vector3::Cross,
            "Length", &Math::Vector3::Length,
            "LengthSquared", &Math::Vector3::LengthSquared,
            "Normalize", &Math::Vector3::GetNormal,
            "Copy", [](const Math::Vector3& vec) { return Math::Vector3(vec); },
            "Distance", [](const Math::Vector3& vec, const Math::Vector3& other) { return (vec - other).Length(); },
            "Lerp", [](const Math::Vector3& vec, const Math::Vector3& other, float t) { return vec + (other - vec) * t; }
        );


        m_lua.new_usertype<Math::Vector2>("Vector2",
            sol::call_constructor, sol::constructors<Math::Vector2(), Math::Vector2(float, float)>(),
            "x", &Math::Vector2::x,
            "y", &Math::Vector2::y,
            sol::meta_function::addition, sol::overload(
                [](const Math::Vector2& vec, Math::Vector2 vec2) { return vec + vec2; },
                [](const Math::Vector2& vec, float scalar) { return vec + scalar; },
                [](float scalar, const Math::Vector2& vec) { return vec + scalar; }
            ),
            sol::meta_function::subtraction, sol::overload(
                [](const Math::Vector2& vec, const Math::Vector2& vec2) { return vec - vec2; },
                [](const Math::Vector2& vec, float scalar) { return vec - scalar; },
                [](float scalar, const Math::Vector2& vec) { return vec - scalar; }
            ),

            sol::meta_function::division, sol::overload(
                [](const Math::Vector2& vec, Math::Vector2 vec2) { return vec / vec2; },
                [](const Math::Vector2& vec, float scalar) { return vec / scalar; },
                [](float scalar, const Math::Vector2& vec) { return vec / scalar; }
            ),
            sol::meta_function::multiplication, sol::overload(
                [](const Math::Vector2& vec, Math::Vector2 vec2) { return vec * vec2; },
                [](const Math::Vector2& vec, float scalar) { return vec * scalar; },
                [](float scalar, const Math::Vector2& vec) { return vec * scalar; }
            ),
            "Dot", &Math::Vector2::Dot,
            "Cross", &Math::Vector2::Cross,
            "Length", &Math::Vector2::Length,
            "Normalize", &Math::Vector2::GetNormal
        );

        m_lua.new_usertype<Math::Matrix>("Transform",
            sol::call_constructor, sol::constructors<Math::Matrix()>(),
            "GetPosition", &Math::Matrix::GetPosition,
            "SetPosition", &Math::Matrix::SetPosition,
            "LookAt", &Math::Matrix::LookAt,
            "GetFront", &Math::Matrix::GetFront,
            "GetLeft", &Math::Matrix::GetLeft,
            "GetUp", &Math::Matrix::GetUp,
            "GetScale", &Math::Matrix::GetScale,
            "GetRotation", &Math::Matrix::GetRotationXYZInRads,
            "Inverse", &Math::Matrix::GetInverse,
            "TransformPoint", [](const Math::Matrix& matrix, const Math::Vector3& point) { return point.Transform(matrix); },
            "TransformDirection", [](const Math::Matrix& matrix, const Math::Vector3& direction) { return direction.TransformNormal(matrix); },
            sol::meta_function::multiplication, [](const Math::Matrix& a, const Math::Matrix& b) { return a * b; }
        );


        m_lua.new_usertype<Physics::RaycastHit>("RaycastHit",
            "hasHit", &Physics::RaycastHit::hasHit,
            "position", &Physics::RaycastHit::position,
            "normal", &Physics::RaycastHit::normal,
            "distance", &Physics::RaycastHit::distance,
            "gameObject", &Physics::RaycastHit::gameObject
        );

        // ---- Objects
        m_lua.set_function("GetGameObjectWithName", &GetGameObjectWithName);
        // A material asset by file name ("Water.material"), nil when there is none. Shared by every object using it
        m_lua.set_function("GetMaterial", [](const std::string& name) { return ResourceManager::GetInstance()->GetResource<DefaultMaterial>(name, true); });
        m_lua.set_function("FindGameObjectsWithPrefix", [](const std::string& prefix) { return sol::as_table(ObjectManager::GetInstance()->FindGameObjectsWithPrefix(prefix)); });
        m_lua.set_function("CreateObject", &CreateGameObject);
        m_lua.set_function("AddComponentToGameObject", &AddComponentToGameObject);
        m_lua.set_function("SpawnPrefab", &SpawnPrefab);
        m_lua.set_function("SpawnPrefabAt", sol::overload(
            [](const std::string& name, const Math::Vector3& position) { return SpawnPrefabAt(name, position, 0.0f); },
            [](const std::string& name, const Math::Vector3& position, float yaw) { return SpawnPrefabAt(name, position, yaw); }
        ));
        m_lua.set_function("Destroy", [](GameObject* gameObject) { ObjectManager::GetInstance()->QueueDestroy(gameObject); });
        m_lua.set_function("IsAlive", [](GameObject* gameObject) { return ObjectManager::GetInstance()->IsAlive(gameObject) && gameObject->IsActive(); });

        // ---- Messaging between scripts, every object has its own lua state
        // value can be anything, a missing one arrives as 0. Variadic: a sol::object parameter refuses a missing
        // argument, and old scripts still passing a 4th argument (the removed vector) get a warning instead of an error
        m_lua.set_function("SendMessage",
            [](sol::this_state ts, GameObject* target, const std::string& name, sol::variadic_args args)
            {
                if (args.size() > 1)
                {
                    static std::unordered_set<std::string> warned;
                    if (warned.insert(name).second)
                    {
                        Logger::Warning("SendMessage(\"{}\"): more than one value, the rest is ignored. Send several values as a table: SendMessage(target, name, {{ amount = 10, position = p }})", name);
                    }
                }
                const sol::object value = args.size() > 0 ? args.get<sol::object>(0) : sol::object();
                return SendMessageToObject(ts, target, name, value, GetThis(ts));
            }
        );
        m_lua.set_function("SetGlobal", [](const std::string& name, double value) { s_globalNumbers[name] = value; });
        m_lua.set_function("GetGlobal", [](const std::string& name) { auto it = s_globalNumbers.find(name); return it != s_globalNumbers.end() ? it->second : 0.0; });
        m_lua.set_function("AddGlobal", [](const std::string& name, double delta) { return s_globalNumbers[name] += delta; });
        m_lua.set_function("SetGlobalString", [](const std::string& name, const std::string& value) { s_globalStrings[name] = value; });
        m_lua.set_function("GetGlobalString", [](const std::string& name) { auto it = s_globalStrings.find(name); return it != s_globalStrings.end() ? it->second : std::string(); });

        // ---- Physics
        m_lua.set_function("Raycast", &Physics::Raycast);
        m_lua.set_function("RaycastIgnore", &Physics::RaycastIgnore);
        m_lua.set_function("RaycastStatic", &Physics::RaycastStatic);
        // The height of the terrain under (or over) a point: the highest terrain at that x, z, nil when there is none
        m_lua.set_function("GetTerrainHeight", [](const Math::Vector3& position) -> sol::optional<float>
        {
            bool found = false;
            float best = -FLT_MAX;
            for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
            {
                auto terrain = object->IsActive() ? object->GetComponentOfType<TerrainComponent>() : nullptr;
                float height = 0.0f;
                if (terrain && terrain->GetHeightAt(position, height) && height > best)
                {
                    best = height;
                    found = true;
                }
            }
            if (found) return best;
            return sol::nullopt;
        });
        m_lua.set_function("OverlapSphere", [](const Math::Vector3& center, float radius) { return sol::as_table(Physics::OverlapSphere(center, radius)); });
        m_lua.set_function("CreateJoint", [](const std::string& type, GameObject* objectA, GameObject* objectB, const Math::Vector3& anchor, const Math::Vector3& axis)
        {
            PhysXManager::JointType jointType = PhysXManager::JointType::BallJoint;
            if (type == "Hinge") jointType = PhysXManager::JointType::HingeJoint;
            else if (type == "Fixed") jointType = PhysXManager::JointType::FixedJoint;
            return PhysXManager::GetInstance()->CreateJoint(jointType, GetActor(objectA), GetActor(objectB), anchor, axis) != nullptr;
        });
        m_lua.set_function("CreateHingeJoint", [](GameObject* objectA, GameObject* objectB, const Math::Vector3& anchor, const Math::Vector3& axis, float lowerDegrees, float upperDegrees)
        {
            PxJoint* joint = PhysXManager::GetInstance()->CreateJoint(PhysXManager::JointType::HingeJoint, GetActor(objectA), GetActor(objectB), anchor, axis);
            if (auto revolute = joint ? joint->is<PxRevoluteJoint>() : nullptr)
            {
                revolute->setLimit(PxJointAngularLimitPair(Math::ConvertToRadians(lowerDegrees), Math::ConvertToRadians(upperDegrees)));
                revolute->setRevoluteJointFlag(PxRevoluteJointFlag::eLIMIT_ENABLED, true);
                return true;
            }
            return false;
        });

        // Trees (TreeCutting.h): fell a standing tree / cut a piece where the ray hits
        m_lua.set_function("CutTree", [](const Math::Vector3& origin, const Math::Vector3& direction, sol::optional<float> maxDistance, sol::optional<GameObject*> ignore)
        {
            return TreeCutting::Cut(origin, direction, maxDistance.value_or(3.0f), ignore.value_or(nullptr));
        });
        // Two results: whether it can cut, and why not when the ray hits a tree that can't be cut there (else nil)
        m_lua.set_function("CanCutTree", [](const Math::Vector3& origin, const Math::Vector3& direction, sol::optional<float> maxDistance, sol::optional<GameObject*> ignore)
        {
            std::string reason;
            const bool can = TreeCutting::CanCut(origin, direction, maxDistance.value_or(3.0f), ignore.value_or(nullptr), &reason);
            return std::make_tuple(can, reason.empty() ? sol::optional<std::string>() : sol::optional<std::string>(reason));
        });
        m_lua.set_function("IsTreePiece", [](GameObject* object)
        {
            return object != nullptr && object->GetComponentOfType<TreePieceComponent>() != nullptr;
        });
        m_lua.set_function("SetTreeCutSettings", [](sol::table values)
        {
            TreeCutting::Settings& settings = TreeCutting::GetSettings();
            settings.WoodDensity = values.get_or("WoodDensity", settings.WoodDensity);
            settings.BranchStrength = values.get_or("BranchStrength", settings.BranchStrength);
            settings.BranchStiffness = values.get_or("BranchStiffness", settings.BranchStiffness);
            settings.BranchDamping = values.get_or("BranchDamping", settings.BranchDamping);
            settings.BranchSwing = values.get_or("BranchSwing", settings.BranchSwing);
            settings.MinBranchRadius = values.get_or("MinBranchRadius", settings.MinBranchRadius);
            settings.TopBranchCull = values.get_or("TopBranchCull", settings.TopBranchCull);
            settings.MinPieceLength = values.get_or("MinPieceLength", settings.MinPieceLength);
            settings.CutGap = values.get_or("CutGap", settings.CutGap);
            settings.FellPush = values.get_or("FellPush", settings.FellPush);
            settings.MaxAimDistance = values.get_or("MaxAimDistance", settings.MaxAimDistance);
            settings.BranchFadeDelay = values.get_or("BranchFadeDelay", settings.BranchFadeDelay);
            settings.BranchFadeTime = values.get_or("BranchFadeTime", settings.BranchFadeTime);
            settings.RollingResistance = values.get_or("RollingResistance", settings.RollingResistance);
        });

        // ---- Rendering & GUI
        m_lua.set_function("DrawLine", &DrawLine);
        m_lua.set_function("DrawLineColor", [](const Math::Vector3& start, const Math::Vector3& end, float r, float g, float b) { Render::DrawLine(start, end, Math::Vector4(r, g, b, 1.0f)); });
        m_lua.set_function("DrawText", sol::overload(
            [](const std::string& text, const Math::Vector2& position) { Render::DrawText2D(text, GameToWindow(position.x, position.y)); },
            [](const std::string& text, float x, float y) { Render::DrawText2D(text, GameToWindow(x, y)); }
        ));
        m_lua.set_function("DrawTextEx", [](const std::string& text, float x, float y, float r, float g, float b, float a, float scale)
        {
            RenderManager::GetInstance()->GetGuiManager()->Text(text, GameToWindow(x, y), Math::Vector4(r, g, b, a), scale);
        });
        m_lua.set_function("GetTextWidth", [](const std::string& text, float scale) { return RenderManager::GetInstance()->GetGuiManager()->GetTextSize(text, scale).x; });
        m_lua.set_function("DrawRect", [](float x, float y, float w, float h, float r, float g, float b, float a)
        {
            RenderManager::GetInstance()->GetGuiManager()->Rect(GameToWindow(x, y), Math::Vector2(w, h), Math::Vector4(r, g, b, a));
        });
        m_lua.set_function("DrawRectOutline", [](float x, float y, float w, float h, float r, float g, float b, float a, float thickness)
        {
            RenderManager::GetInstance()->GetGuiManager()->RectOutline(GameToWindow(x, y), Math::Vector2(w, h), Math::Vector4(r, g, b, a), thickness);
        });
        m_lua.set_function("GetScreenSize", []() { return Render::GetViewportSizef(); });
        m_lua.set_function("WorldToScreen", &WorldToScreen);
        m_lua.set_function("ScreenPointToRay", &ScreenPointToRay);
        m_lua.set_function("DrawCircle", [](const Math::Vector3& center, float radius, float r, float g, float b)
        {
            Render::DrawWireCircle(center, Math::Vector3(1.0f, 0.0f, 0.0f), Math::Vector3(0.0f, 0.0f, 1.0f), radius, Math::Vector4(r, g, b, 1.0f));
        });
        m_lua.set_function("SetCameraFov", [](float degrees)
        {
            if (auto camera = dynamic_cast<PerspectiveCamera*>(Render::GetCamera()))
            {
                camera->m_fov = Math::ConvertToRadians(std::clamp(degrees, 10.0f, 150.0f));
            }
        });
        UIManager::RegisterLuaBindings(m_lua);
        m_lua.set_function("MakeTransform", [](const Math::Vector3& position, const Math::Vector3& rotation) { return Math::Matrix::MakeRotationXYZAndTranslate(rotation, position); });

        // ---- Audio
        m_lua.set_function("PlaySound", sol::overload(
            [](const std::string& name, const Math::Vector3& position) { PlaySoundAt(name, position, 1.0f, true); },
            [](const std::string& name, const Math::Vector3& position, float volume) { PlaySoundAt(name, position, volume, true); }
        ));
        m_lua.set_function("PlaySound2D", sol::overload(
            [](const std::string& name) { PlaySoundAt(name, Math::Vector3(0.0f, 0.0f, 0.0f), 1.0f, false); },
            [](const std::string& name, float volume) { PlaySoundAt(name, Math::Vector3(0.0f, 0.0f, 0.0f), volume, false); }
        ));

        // ---- Properties shown on the script component in the editor
        m_lua.set_function("Properties", [this](const sol::table& declaration, sol::this_state state) { return DeclareProperties(declaration, state); });
        m_lua.set_function("Asset", [](const std::string& kind, sol::optional<std::string> defaultFile, sol::this_state state)
        {
            ScriptProperty::Kind type;
            ResourceType assetType;
            if (!ScriptProperty::ParseKind(kind, type, assetType) || type != ScriptProperty::Kind::Asset)
            {
                Logger::Error("Asset(\"{}\"): unknown asset kind, use audio, animation, prefab, material, model, texture, scene or script", kind);
                return MakePropertyMarker(state, "string", false, sol::make_object(state, defaultFile.value_or("")));
            }
            return MakePropertyMarker(state, kind, false, sol::make_object(state, defaultFile.value_or("")));
        });
        m_lua.set_function("List", [](const sol::object& first, sol::optional<sol::table> defaults, sol::this_state state)
        {
            lua_State* L = state;
            // List{ 1, 2 } infers the kind from the first element, List("audio", { ... }) names it
            if (first.get_type() == sol::type::table)
            {
                const sol::table values = first.as<sol::table>();
                ScriptProperty probe;
                probe.IsList = true;
                if (values.size() == 0 || !InferPropertyKind(values[1], probe.Type))
                {
                    Logger::Error("List{{...}} needs a first element to know its kind, use List(\"kind\") for an empty list");
                    probe.Type = ScriptProperty::Kind::String;
                }
                return MakePropertyMarker(L, probe.KindName(), true, values);
            }
            std::string kind = first.get_type() == sol::type::string ? first.as<std::string>() : "";
            ScriptProperty::Kind type;
            ResourceType assetType;
            if (!ScriptProperty::ParseKind(kind, type, assetType))
            {
                Logger::Error("List(\"{}\"): unknown kind, use number, boolean, string, vector3 or an asset kind (audio, animation, prefab...)", kind);
                kind = "string";
            }
            return MakePropertyMarker(L, kind, true, defaults ? sol::object(*defaults) : sol::object(sol::table(L, sol::create)));
        });

        // ---- Game flow and utilities
        m_lua.set_function("SetCursorLocked", &SetCursorLocked);
        m_lua.set_function("RestartGame", []() { s_restartRequested = true; });
        m_lua.set_function("GetTime", []() { return TimeManager::GetLifeTime(); });
        m_lua.set_function("SetTimeScale", [](float scale) { s_timeScale = std::clamp(scale, 0.0f, 8.0f); });
        m_lua.set_function("GetTimeScale", []() { return s_timeScale; });
        // The volume bakes first and then rebakes every reflection probe
        const auto bakeLighting = []()
        {
            RenderManager::GetInstance()->GetIrradianceVolumeManager()->RequestBake();
            RenderManager::GetInstance()->GetReflectionProbeManager()->RequestBakeAll();
        };
        m_lua.set_function("BakeLighting", bakeLighting);
        m_lua.set_function("BakeReflectionProbes", bakeLighting);
        m_lua.set_function("Log", [](const std::string& message) { Logger::Info(message); });
        m_lua.set_function("LogWarning", [](const std::string& message) { Logger::Warning(message); });
        m_lua.set_function("LogError", [](const std::string& message) { Logger::Error(message); });
        m_lua.set_function("HasLaunchArgument", [](const std::string& name) { return std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), name) != IOManager::LaunchArguments.end(); });
        m_lua.set_function("QuitApplication", []() { PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0); });


        m_lua.new_usertype<InputManager>("Input",
            "GetKeyPressed", &InputManager::GetKeyPressed,
            "GetKeyReleased", &InputManager::GetKeyReleased,
            "GetKeyHeld", &InputManager::GetKeyHeld,
            "GetMouseMovement", &InputManager::GetMouseMovement,
            "GetMousePosition", [](InputManager&) { return GetMousePosition(); },
            "GetMouseWheel", &InputManager::GetMouseWheel
        );

        m_lua.new_usertype<NavigationManager>("Navigation",
            "GetRandomPointInRadius", &NavigationManager::GetRandomPointInRadius,
            "GetClosestPoint", &NavigationManager::GetClosestPoint,
            "IsPointOnNavMesh", &NavigationManager::IsPointOnNavMesh,
            "GetPathLength", &NavigationManager::GetPathLength,
            "HasNavMesh", &NavigationManager::HasNavMesh
        );

    }
    catch (const sol::error& e) {
        Assert(false, std::string("Unable to create lua bindings " + std::string(e.what())).c_str());
    }

    // Mathf and Util, written in Lua on top of the bindings
    for (const char* source : LuaUtilLibrary::Sources)
    {
        auto result = m_lua.safe_script(source, sol::script_pass_on_error, "SpectralUtil");
        if (!result.valid())
        {
            sol::error error = result;
            Logger::Error("The Lua util library failed to load: {}", error.what());
        }
    }
    // Every script state gets its own random sequence, LuaJIT starts each one with the same seed
    static std::mt19937 seeds(std::random_device{}());
    m_lua["math"]["randomseed"](static_cast<double>(seeds() % 2147483647u));
}

void Script::AddComponentToGameObject(GameObject* gameObject, const std::string& componentName)
{
    if (!ObjectManager::GetInstance()->IsAlive(gameObject))
    {
        return;
    }
    std::shared_ptr<Component> component = nullptr;

    if (componentName == "Mesh")
    {
        component = ComponentFactory::CreateComponent(gameObject,Component::Type::Mesh);
        std::dynamic_pointer_cast<MeshComponent>(component)->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
        gameObject->AddComponent(component);
    }
    else if (componentName == "Rigidbody")
    {
        // Physics lives on the mesh component, turn its actor dynamic
        if (auto mesh = gameObject->GetComponentOfType<MeshComponent>())
        {
            mesh->SetPhysicsType(PhysXManager::PhysicsType::DynamicActor);
            mesh->Start();
        }
        else
        {
            Logger::Error("AddComponentToGameObject: Rigidbody requires a Mesh component on {}", gameObject->GetName());
        }
        return;
    }
    else if (componentName == "Ragdoll")
    {
        component = ComponentFactory::CreateComponent(gameObject, Component::Type::Ragdoll);
        gameObject->AddComponent(component);

        gameObject->GetComponentOfType<RagdollComponent>()->Start();
        


        return;
    }
    else if (componentName == "Rope")
    {
        // Built on its first Update, tied to this object (Attach Start) and laid out along its down axis
        component = ComponentFactory::CreateComponent(gameObject, Component::Type::Rope);
        gameObject->AddComponent(component);
        component->Start();
        return;
    }
    else if (componentName == "CubeCollider")
    {
        // Mesh components already have a convex collider
        return;
    }
    else if (componentName == "Light")
    {
        component = ComponentFactory::CreateComponent(gameObject, Component::Type::Light);
        gameObject->AddComponent(component);
    }
    else
    {
        Logger::Error("AddComponentToGameObject: unknown component {}", componentName);
    }
    if (component != nullptr)
    {
        component->Start();
    }
}
