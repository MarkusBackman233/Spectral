#include "UndoComponent.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "Editor.h"
#include "rapidjson/document.h"
#include "ScriptComponent.h"

UndoComponent::UndoComponent(Action action, GameObject* owner, Component* component)
    : m_action(action)
    , m_objectId(owner->GetId())
    , m_type(component->GetComponentType())
{
    const auto& components = owner->GetComponents();
    for (size_t i = 0; i < components.size(); i++)
    {
        if (components[i].get() == component)
        {
            m_index = i;
            break;
        }
    }
}

UndoComponent::~UndoComponent()
{
}

std::shared_ptr<UndoComponent> UndoComponent::Added(GameObject* owner, Component* component)
{
    return std::shared_ptr<UndoComponent>(new UndoComponent(Action::Added, owner, component));
}

std::shared_ptr<UndoComponent> UndoComponent::Removed(GameObject* owner, std::shared_ptr<Component> component)
{
    auto undo = std::shared_ptr<UndoComponent>(new UndoComponent(Action::Removed, owner, component.get()));
    // Kept alive by the undo action, it must not render, play or collide while it is removed
    ObjectManager::GetInstance()->UnregisterComponent(component);
    component->OnActiveChanged(false);
    undo->m_removedComponent = std::move(component);
    return undo;
}

std::shared_ptr<UndoComponent> UndoComponent::Changed(GameObject* owner, Component* component, std::string previousState)
{
    auto undo = std::shared_ptr<UndoComponent>(new UndoComponent(Action::Changed, owner, component));
    undo->m_state = std::move(previousState);
    return undo;
}

std::string UndoComponent::SaveState(Component* component)
{
    switch (component->GetComponentType())
    {
    // Vegetation saves nothing, so it can not be rebuilt. Terrain can: the restored component shares the loaded
    // TerrainData (by its file), the heights and paint have their own undo (UndoTerrain)
    case Component::Type::Vegetation:
        return std::string();
    default:
        return Json(component->SaveComponent()).ToString();
    }
}

void UndoComponent::Execute()
{
    GameObject* owner = FindGameObject(m_objectId);
    if (owner == nullptr)
    {
        return;
    }
    // Property windows (script or audio selection) may point at the component that is replaced
    Editor::GetInstance()->SetPropertyWindow(nullptr);

    auto& components = owner->GetComponents();
    auto findComponent = [&]() -> std::shared_ptr<Component>
    {
        if (m_index < components.size() && components[m_index]->GetComponentType() == m_type)
        {
            return components[m_index];
        }
        for (const auto& component : components)
        {
            if (component->GetComponentType() == m_type)
            {
                return component;
            }
        }
        return nullptr;
    };

    switch (m_action)
    {
    case Action::Added:
    {
        if (auto component = findComponent())
        {
            ObjectManager::GetInstance()->UnregisterComponent(component);
            component->OnActiveChanged(false);
            owner->RemoveComponent(component);
        }
        break;
    }
    case Action::Removed:
    {
        components.insert(components.begin() + std::min(m_index, components.size()), m_removedComponent);
        ObjectManager::GetInstance()->RegisterComponent(m_removedComponent);
        if (owner->IsActive())
        {
            m_removedComponent->OnActiveChanged(true);
        }
        m_removedComponent = nullptr;
        break;
    }
    case Action::Changed:
    {
        auto current = findComponent();
        if (current == nullptr)
        {
            break;
        }
        rapidjson::Document document;
        if (document.Parse(m_state.c_str()).HasParseError() || !document.IsObject())
        {
            Logger::Error("Could not undo the change to {}", current->GetComponentName());
            break;
        }
        auto restored = ComponentFactory::CreateComponent(owner, m_type);
        if (restored == nullptr)
        {
            break;
        }
        restored->LoadComponent(document);
        // While playing, the restored script component keeps running the script with the restored values
        if (m_type == Component::Type::Script)
        {
            std::static_pointer_cast<ScriptComponent>(restored)->TakeOverRunningScript(*std::static_pointer_cast<ScriptComponent>(current));
        }

        ObjectManager::GetInstance()->UnregisterComponent(current);
        current->OnActiveChanged(false);
        auto it = std::find(components.begin(), components.end(), current);
        *it = restored;
        break;
    }
    }
}
