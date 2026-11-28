#include "UndoConvertToPrefab.h"
#include "GameObject.h"

UndoConvertToPrefab::UndoConvertToPrefab(const GameObject* object, const std::filesystem::path& prefabFile, bool createdFile)
    : m_objectId(object->GetId())
{
    // An existing prefab that was overwritten is kept, its old contents are gone
    if (createdFile)
    {
        m_createdFile = std::make_shared<UndoAssetOperation>(std::vector<UndoAssetOperation::Move>{});
        m_createdFile->AddCreatedFile(prefabFile);
    }
}

UndoConvertToPrefab::~UndoConvertToPrefab()
{
}

void UndoConvertToPrefab::Execute()
{
    if (GameObject* object = FindGameObject(m_objectId))
    {
        object->SetPrefab(nullptr);
    }
    if (m_createdFile)
    {
        m_createdFile->Execute();
    }
}
