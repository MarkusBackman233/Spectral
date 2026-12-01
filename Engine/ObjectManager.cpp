#include "DefaultMaterial.h"
#include "ObjectManager.h"
#include "PhysicsVisualizer.h"
#include <iostream>
#include "Logger.h"
#include "Component.h"
#include "CameraComponent.h"
#include "ScriptComponent.h"
#include "PhysXManager.h"
#include "iRender.h"
#include "MeshComponent.h"

ObjectManager::ObjectManager() : m_currentlyReserved(1000)
{
    Logger::Info("ObjectManager initialized");
    m_gameObjects.reserve(m_currentlyReserved);
}

void ObjectManager::Deinitialize()
{
    m_destroyQueue.clear();
    m_aliveObjects.clear();
    m_gameObjects.clear();
}

GameObject* ObjectManager::CreateObject(const std::string& name, bool destroyObjectOnReset /* = false*/, size_t forceId /*= 0*/)
{

    if (m_gameObjects.size() >= m_currentlyReserved)
    {
        m_currentlyReserved += 10000;
        m_gameObjects.reserve(m_currentlyReserved);
    }

	auto it = m_gameObjects.emplace(!forceId ? std::make_unique<GameObject>() : std::make_unique<GameObject>(forceId));
    GameObject* gameObject = it.first->get();
    gameObject->SetName(name);
    static unsigned long long creationCounter = 0;
    gameObject->SetCreationIndex(++creationCounter);
    m_aliveObjects.insert(gameObject);

    if (destroyObjectOnReset)
    {
        gameObject->DestroyOnReset();
    }

    return gameObject;
}

void ObjectManager::Destroy(GameObject* gameObject)
{
    Assert(gameObject != nullptr, "Cannot destroy null gameObject!");
    if (!IsAlive(gameObject))
    {
        return;
    }
    const std::vector<GameObject*> children = gameObject->GetChildren();
    for (GameObject* child : children)
    {
        Destroy(child);
    }

    gameObject->SetParent(nullptr);
    for (auto& component : gameObject->GetComponents())
    {
        UnregisterComponent(component);
    }
    auto it = std::find_if(m_gameObjects.begin(), m_gameObjects.end(),
        [gameObject](const std::unique_ptr<GameObject>& p) { return p->GetId() == gameObject->GetId(); });
    m_aliveObjects.erase(gameObject);
    if (it != m_gameObjects.end())
    {
        m_gameObjects.erase(it);
    }
}

void ObjectManager::QueueDestroy(GameObject* gameObject)
{
    if (gameObject == nullptr || !IsAlive(gameObject))
    {
        return;
    }
    if (std::find(m_destroyQueue.begin(), m_destroyQueue.end(), gameObject) == m_destroyQueue.end())
    {
        m_destroyQueue.push_back(gameObject);
    }
}

void ObjectManager::ProcessDestroyQueue()
{
    // Destroying an object can queue more objects, so swap the queue out first
    while (!m_destroyQueue.empty())
    {
        std::vector<GameObject*> queue;
        queue.swap(m_destroyQueue);
        for (GameObject* gameObject : queue)
        {
            if (!IsAlive(gameObject))
            {
                continue;
            }
            if (gameObject->ShouldDestroyOnReset())
            {
                // Scene objects a script attached to it are hidden, not destroyed with it: they come back on reset
                std::function<void(GameObject*)> detachSceneObjects = [&](GameObject* object)
                {
                    for (GameObject* child : object->GetChildren())
                    {
                        if (child->ShouldDestroyOnReset())
                        {
                            detachSceneObjects(child);
                        }
                        else
                        {
                            child->SetParent(nullptr);
                            child->SetActive(false);
                        }
                    }
                };
                detachSceneObjects(gameObject);
                Destroy(gameObject);
            }
            else
            {
                // Scene objects come back when the simulation resets
                gameObject->SetActive(false);
            }
        }
    }
}

bool ObjectManager::IsAlive(const GameObject* gameObject) const
{
    return gameObject != nullptr && m_aliveObjects.find(gameObject) != m_aliveObjects.end();
}

GameObject* ObjectManager::FindGameObject(const std::string& name) const
{
    for (const auto& gameObject : m_gameObjects)
    {
        if (gameObject->IsActive() && gameObject->GetName() == name)
        {
            return gameObject.get();
        }
    }
    // Disabled objects too, a script has to find a switched off group to switch it on. Removed ones never
    for (const auto& gameObject : m_gameObjects)
    {
        if (!gameObject->IsRemoved() && gameObject->GetName() == name)
        {
            return gameObject.get();
        }
    }
    return nullptr;
}

std::vector<GameObject*> ObjectManager::FindGameObjectsWithPrefix(const std::string& prefix) const
{
    std::vector<GameObject*> result;
    for (const auto& gameObject : m_gameObjects)
    {
        if (gameObject->IsActive() && gameObject->GetName().rfind(prefix, 0) == 0)
        {
            result.push_back(gameObject.get());
        }
    }
    std::sort(result.begin(), result.end(), [](GameObject* a, GameObject* b) { return a->GetName() < b->GetName(); });
    return result;
}

std::vector<GameObject*> ObjectManager::GetGameObjectSnapshot() const
{
    std::vector<GameObject*> snapshot;
    snapshot.reserve(m_gameObjects.size());
    for (const auto& gameObject : m_gameObjects)
    {
        snapshot.push_back(gameObject.get());
    }
    return snapshot;
}

void ObjectManager::RegisterComponent(std::shared_ptr<Component> component)
{
    std::unique_lock lock(m_getObjectsMutex); // Exclusive lock, this modifies the component lists
    auto type = component->GetComponentType();

    if (m_components.find(component->GetComponentType()) == m_components.end())
    {
        m_components[type] = std::vector<std::weak_ptr<Component>>();
    }

    m_components[type].push_back(component);
}

void ObjectManager::UnregisterComponent(std::shared_ptr<Component> component)
{
    auto type = component->GetComponentType();
    std::unique_lock lock(m_getObjectsMutex); // Exclusive lock for writing
    auto it = m_components.find(type);
    if (it != m_components.end()) {
        auto& componentList = it->second;

        componentList.erase(
            std::remove_if(componentList.begin(), componentList.end(),
                [&component](const std::weak_ptr<Component>& wptr) {
            auto sptr = wptr.lock();
            return sptr == nullptr || sptr == component;
        }),
            componentList.end()
        );
    }
}

std::vector<std::weak_ptr<Component>> ObjectManager::GetComponentsOfType(Component::Type type)
{
    std::shared_lock lock(m_getObjectsMutex); // Shared lock for reading

    auto it = m_components.find(type);
    if (it != m_components.end())
    {
        return it->second;
    }
    return std::vector<std::weak_ptr<Component>>();
}

void ObjectManager::Start()
{
    m_destroyQueue.clear();
    // Scripts can spawn objects in Start, iterate over a snapshot so the set can grow safely.
    // Objects spawned by scripts are started by the spawn call itself.
    const std::vector<GameObject*> objects = GetGameObjectSnapshot();
    for (auto* object : objects)
    {
        object->Start();
    }

    for (auto* object : objects)
    {
        if (!IsAlive(object)) continue;
        const auto components = object->GetComponents();
        for (const auto& component : components)
        {
            if (component->Is<ScriptComponent>() == nullptr)
            {
                component->Start();
            }
        }
    }

    // Objects that start switched off (a disabled group) drop their physics until they are enabled
    for (auto* object : objects)
    {
        if (IsAlive(object) && !object->IsActive() && !object->IsRemoved())
        {
            const auto components = object->GetComponents();
            for (const auto& component : components)
            {
                component->OnActiveChanged(false);
            }
        }
    }

    for (auto* object : objects) 
    {
        if (!IsAlive(object)) continue;
        const auto components = object->GetComponents();
        for (const auto& component : components)
        {
            if (auto* script = component->Is<ScriptComponent>())
            {
                // A script on a disabled object starts when the object is first enabled (Update), not at play start
                if (object->IsActive())
                {
                    script->Start();
                }
                else
                {
                    script->SetStartPending(true);
                }
            }
        }
    }

    ProcessDestroyQueue();
}

void ObjectManager::Reset()
{
    m_destroyQueue.clear();
    // Shader values and textures Lua set on material assets
    if (this == GetMainInstance())
    {
        DefaultMaterial::RestoreRuntimeChanges();
    }
    std::vector<GameObject*> objectsToDestroy;

    for (auto& object : m_gameObjects)
    {
        if (object->ShouldDestroyOnReset())
        {
            objectsToDestroy.push_back(object.get());
        }
        else if (object->IsRemoved())
        {
            object->SetActive(true);
        }

        object->Reset();
        for (const auto& component : object->GetComponents())
        {
            component->Reset();
        }
    }

    for (size_t i = 0; i < objectsToDestroy.size(); i++)
    {
        Destroy(objectsToDestroy[i]);
    }
    // Every object is back under its parent with its own Enabled from the start, which ones are on follows from them
    for (auto& object : m_gameObjects)
    {
        if (object->GetParent() == nullptr)
        {
            object->RefreshEnabledInHierarchy();
        }
    }
}

void ObjectManager::Update(float deltaTime)
{
    const std::vector<GameObject*> objects = GetGameObjectSnapshot();
    for (auto* object : objects)
    {
        if (!IsAlive(object) || !object->IsActive()) continue;
        // Copy, scripts are allowed to add components while updating
        const auto components = object->GetComponents();
        for (const auto& component : components)
        {
            if (auto* script = component->Is<ScriptComponent>(); script && script->IsStartPending())
            {
                script->SetStartPending(false);
                script->Start();
            }
            component->Update(deltaTime);
        }
    }
    ProcessDestroyQueue();
}

void ObjectManager::LateUpdate(float deltaTime)
{
    const std::vector<GameObject*> objects = GetGameObjectSnapshot();
    for (auto* object : objects)
    {
        if (!IsAlive(object) || !object->IsActive()) continue;
        const auto components = object->GetComponents();
        for (const auto& component : components)
        {
            component->LateUpdate(deltaTime);
        }
    }
    ProcessDestroyQueue();
}

void ObjectManager::Render()
{
    // The physics scene belongs to the scene's objects, other worlds would draw its shapes too
    if (this == GetMainInstance())
    {
        PhysicsVisualizer::Draw();
    }
    // Skeletons first, objects attached to bones have to be moved before they are drawn
    for (const auto& object : m_gameObjects)
    {
        if (!object->IsActive())
        {
            continue;
        }
        if (auto meshComponent = object->GetComponentOfType<MeshComponent>())
        {
            meshComponent->UpdatePose();
        }
    }
    for (const auto& object : m_gameObjects)
    {
        if (!object->IsActive())
        {
            continue;
        }
        for (const auto& component : object->GetComponents())
        {
            component->Render();
        }
    }
}

GameObject* ObjectManager::GetMainCameraGameObject()
{
    auto cameras = ObjectManager::GetInstance()->GetComponentsOfType(Component::Type::Camera);
    // The first camera whose object is enabled (a disabled camera doesn't drive the view)
    for (auto& component : cameras)
    {
        if (auto camera = component.lock(); camera && camera->GetOwner()->IsActive())
        {
            return camera->GetOwner();
        }
    }
    return nullptr;

}
