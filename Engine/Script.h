#pragma once
#include "pch.h"

#define SOL_LUAJIT 1
//#define SOL_ALL_SAFETIES_ON 1
//#define SOL_EXCEPTIONS_SAFE_PROPAGATION  1
#include "src/External/Sol2/sol.hpp"
#include "Vector3.h"
#include "LoadableResource.h"
#include <unordered_set>
#include "Json.h"
#include "rapidjson/document.h"
class GameObject;

// A value a script declares with Properties { ... } at the top of its file. The editor shows it on the script
// component, and the component saves the values changed from the script's defaults. Assets are file names
struct ScriptProperty
{
	enum class Kind { Number, Boolean, String, Vector3, Asset };
	struct Value
	{
		double Number = 0.0;
		bool Boolean = false;
		std::string String; // also the file name of an asset
		Math::Vector3 Vector;
	};

	std::string Name;
	Kind Type = Kind::Number;
	ResourceType AssetType = ResourceType::Num;
	bool IsList = false;
	std::vector<Value> Values; // one value unless IsList

	bool SameType(const ScriptProperty& other) const { return Type == other.Type && AssetType == other.AssetType && IsList == other.IsList; }
	bool SameValues(const ScriptProperty& other) const;
	// "number", "boolean", "string", "vector3" or the asset kind ("audio", "animation"...)
	std::string KindName() const;
	static bool ParseKind(const std::string& name, Kind& kind, ResourceType& assetType);

	Json::Object Save() const;
	static bool Load(const std::string& name, const rapidjson::Value& object, ScriptProperty& property);
};


class Script : public Resource
{
public:
	Script();
	~Script() {}
	ResourceType GetResourceType() override { return ResourceType::Script; }
	static ResourceType StaticType() { return ResourceType::Script; }
	bool Load(const std::filesystem::path& file) override;

	// overrides are the component's saved property values, used by Properties { ... } while the file runs
	void Start(GameObject* GameObject, const std::vector<ScriptProperty>* overrides = nullptr);
	void Update(float deltaTime);
	// After the physics steps of the frame, "LateUpdate(dt)" in the script when it has one
	void LateUpdate(float deltaTime);
	bool IsStarted() const { return m_started; }
	// The .lua file, in the Scripts folder or where the resource was loaded from
	std::filesystem::path GetScriptFile() const;

	// Writes a property into the table Properties returned to the running script
	void SetLiveProperty(const ScriptProperty& property);
	void SetPropertyOverrides(const std::vector<ScriptProperty>* overrides) { m_propertyOverrides = overrides; }

#ifdef EDITOR
	// Runs the file in a separate Lua state until it calls Properties and returns the declared properties in the
	// order of the file. Top level code before the call runs too, without This. error is empty on success
	static std::vector<ScriptProperty> ReadDeclaredProperties(const std::filesystem::path& file, std::string& error);

	// The script's own top level variables (numbers, booleans, strings, Vector3) as widgets that change them in the
	// running script, for the inspector while the game plays
	void EditVariables();
#endif

	// Called after the physics step for every new contact, other can be null (e.g. the character controller of another object)
	void OnContact(GameObject* other, float impulse, const Math::Vector3& position);
	// Trigger volume overlaps (PhysXManager::DispatchTriggers): other is the object that entered the trigger, or the
	// trigger this object entered
	void OnTriggerEnter(GameObject* other);
	void OnTriggerStay(GameObject* other);
	void OnTriggerLeave(GameObject* other);

	// Calls OnMessage(name, value, sender) in the script, returns the number the script returned (or 0)
	double OnMessage(const std::string& name, double value, GameObject* sender);
	// The same with any value (an object of this script's Lua state), returns whatever the script returned (in this
	// script's Lua state, nil when it returned nothing)
	sol::object CallOnMessage(const std::string& name, const sol::object& value, GameObject* sender);

	// Runtime state shared by every script (globals, sound pool, cursor lock...). Cleared when the game starts and resets.
	static void ResetRuntimeState();
	static void UpdateRuntimeState(float deltaTime);
	static bool ConsumeRestartRequest();
	// Game speed set by scripts (SetTimeScale), 0 pauses. Scales the frame time of components, navigation and physics
	static float GetTimeScale();

private:
	template<typename... Args>
	sol::protected_function_result CallFunction(const char* functionName, Args&&... args);

	static void DrawLine(const Math::Vector3& start,const Math::Vector3& end);
	static GameObject* CreateGameObject(const std::string& name);
	static GameObject* SpawnPrefab(const std::string& name);
	static GameObject* SpawnPrefabAt(const std::string& name, const Math::Vector3& position, float yaw);
	static void StartGameObject(GameObject* gameObject);


	static GameObject* GetGameObjectWithName(const std::string& name);
	static void AddComponentToGameObject(GameObject* gameObject, const std::string& componentName);

	static void DuplicateGameObject(GameObject* duplicate, GameObject* source);

	// value can be anything (an object of the caller's Lua state), each script gets its own copy. Returns the answer in
	// the caller's Lua state: number answers of all the target's scripts added up, or the first answer that isn't a
	// number (copied over, every script has its own Lua state)
	static sol::object SendMessageToObject(lua_State* caller, GameObject* target, const std::string& name, const sol::object& value, GameObject* sender);
	static void PlaySoundAt(const std::string& soundName, const Math::Vector3& position, float volume, bool localize);
	static void SetCursorLocked(bool locked);
	static void ApplyCursorLock();

	void ReloadScript();

	void SetBindings();
	sol::table DeclareProperties(const sol::table& declaration, sol::this_state state);

	sol::state m_lua;
	const std::vector<ScriptProperty>* m_propertyOverrides = nullptr;
	// The tables Properties returned, values are written into them while the game plays
	std::vector<sol::table> m_propertyTables;
	// Set while reading the declaration for the editor
	std::vector<ScriptProperty>* m_declaredProperties = nullptr;
	bool m_started = false;

	// Globals that exist before the script's file runs (bindings, Lua's libraries), the rest are the script's own
	std::unordered_set<std::string> m_builtInGlobals;
};
