#pragma once
#include "Undo.h"
#include "Component.h"

// Undoes adding, removing or editing a component. Removed components are kept alive so they come back as they were,
// edits are undone by rebuilding the component from the state it was saved with before the edit.
class UndoComponent :
    public Undo
{
public:
    // Undo removes the component again
    static std::shared_ptr<UndoComponent> Added(GameObject* owner, Component* component);
    // Undo puts the component back at the index it had. Call before removing it, it is deactivated here
    static std::shared_ptr<UndoComponent> Removed(GameObject* owner, std::shared_ptr<Component> component);
    // Undo restores previousState, which is SaveState from before the edit
    static std::shared_ptr<UndoComponent> Changed(GameObject* owner, Component* component, std::string previousState);

    // The state edits are detected and undone with, empty when the component can not be rebuilt from its saved state
    static std::string SaveState(Component* component);

    ~UndoComponent() override;

    void Execute() override;

private:
    enum class Action
    {
        Added,
        Removed,
        Changed,
    };

    UndoComponent(Action action, GameObject* owner, Component* component);

    Action m_action;
    unsigned long long m_objectId;
    size_t m_index = 0;
    Component::Type m_type;
    std::shared_ptr<Component> m_removedComponent;
    std::string m_state;
};
