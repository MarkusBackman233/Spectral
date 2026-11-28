#include "UndoUnpackPrefab.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "PrefabEditor.h"
#include "Editor.h"

UndoUnpackPrefab::UndoUnpackPrefab(unsigned long long objectId, std::shared_ptr<Prefab> prefab)
    : m_objectId(objectId)
    , m_prefab(std::move(prefab))
{
}

UndoUnpackPrefab::~UndoUnpackPrefab()
{
}

void UndoUnpackPrefab::Execute()
{
    for (auto& object : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (object->GetId() == m_objectId)
        {
            GameObject* instance = object.get();
            Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(nullptr);
            if (GameObject* rebuilt = PrefabEditor::RebuildInstance(instance, m_prefab))
            {
                Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(rebuilt);
            }
            return;
        }
    }
}
