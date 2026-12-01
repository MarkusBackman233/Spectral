#pragma once
#include "pch.h"

#include "Component.h"
#include "Script.h"
class GameObject;


class ScriptComponent :
    public Component
{

public:
    ScriptComponent(GameObject* owner);
    ScriptComponent(GameObject* owner, ScriptComponent* scriptComponent);
    Component::Type GetComponentType() override { return Component::Type::Script; };

    void Start();
    void Reset() override { m_startPending = false; }

    void Update(float deltaTime);
    void LateUpdate(float deltaTime) override;

    // The owner was disabled when the game started: ObjectManager starts the script the first frame it is enabled
    void SetStartPending(bool pending) { m_startPending = pending; }
    bool IsStartPending() const { return m_startPending; }


    Json::Object SaveComponent() override;
    void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
    void ComponentEditor() override;
#endif // EDITOR
    
    std::string GetComponentName() override;
    
    void SetScript(std::shared_ptr<Script> script);
    std::shared_ptr<Script> GetScript() { return m_script; }

    // Values of the script's Properties changed on this object, the rest use the script's defaults
    const std::vector<ScriptProperty>& GetPropertyOverrides() const { return m_properties; }

#ifdef EDITOR
    // Undo replaces the component with one loaded from json. While the game plays, the new one takes over the
    // previous component's running script (same file) and pushes its property values into it
    void TakeOverRunningScript(ScriptComponent& previous);
#endif // EDITOR

private:
#ifdef EDITOR
    void PropertiesEditor();
    // Draws the property's widgets, true when a value changed
    bool PropertyEditor(ScriptProperty& property, bool overridden, bool& reset);
#endif // EDITOR

    std::shared_ptr<Script> m_script;
    std::vector<ScriptProperty> m_properties;
    bool m_startPending = false;

#ifdef EDITOR
    // The declaration read from the file, read again when the file changes
    std::vector<ScriptProperty> m_declared;
    std::string m_declaredError;
    std::filesystem::path m_declaredFile;
    std::filesystem::file_time_type m_declaredTime;
    double m_declaredCheckTime = -1.0;
#endif // EDITOR
};

