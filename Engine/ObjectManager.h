#pragma once
#include "pch.h"
#include "GameObject.h"
#include <unordered_set>
#include "Component.h"
#include <shared_mutex>



class ObjectManager
{
public:
	// The world that is being worked on: the scene, or an editor tool's own world (the prefab editor) while the tool
	// makes it active. Per thread, other threads always see the scene
	static ObjectManager* GetInstance() { return s_active ? s_active : GetMainInstance(); }
	// The scene's objects, regardless of the active world
	static ObjectManager* GetMainInstance() {
		static ObjectManager instance;
		return &instance;
	}
	// nullptr makes the scene active again
	static void SetActiveInstance(ObjectManager* objectManager) { s_active = objectManager; }
	ObjectManager();
	void Deinitialize();
	GameObject* CreateObject(const std::string& name, bool destroyObjectOnReset = false, size_t forceId = 0);
	void Destroy(GameObject* gameObject);
	// Destroys the object at the end of the current update, safe to call from scripts and callbacks
	void QueueDestroy(GameObject* gameObject);
	void ProcessDestroyQueue();
	bool IsAlive(const GameObject* gameObject) const;
	GameObject* FindGameObject(const std::string& name) const;
	std::vector<GameObject*> FindGameObjectsWithPrefix(const std::string& prefix) const;

	const std::unordered_set<std::unique_ptr<GameObject>>& GetGameObjects() { return m_gameObjects; }

	void RegisterComponent(std::shared_ptr<Component> component);
	void UnregisterComponent(std::shared_ptr<Component> component);

	std::vector<std::weak_ptr<Component>> GetComponentsOfType(Component::Type type);

	void Start();
	void Reset();
	void Update(float deltaTime);
	// After the physics steps of the frame, every active component's LateUpdate
	void LateUpdate(float deltaTime);
	void Render();

	GameObject* GetMainCameraGameObject();



private:
	static inline thread_local ObjectManager* s_active = nullptr;

	std::vector<GameObject*> GetGameObjectSnapshot() const;

	std::unordered_set<std::unique_ptr<GameObject>> m_gameObjects;
	std::unordered_set<const GameObject*> m_aliveObjects;
	std::vector<GameObject*> m_destroyQueue;
	std::unordered_map<Component::Type, std::vector<std::weak_ptr<Component>>> m_components;

	mutable std::shared_mutex m_getObjectsMutex;

	size_t m_currentlyReserved;
};
