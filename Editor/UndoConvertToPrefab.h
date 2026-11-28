#pragma once
#include "Undo.h"
#include "UndoAssetOperation.h"

// Turns a converted object back into ordinary objects, the prefab file is removed if the conversion created it
class UndoConvertToPrefab :
    public Undo
{
public:
    UndoConvertToPrefab(const GameObject* object, const std::filesystem::path& prefabFile, bool createdFile);
    ~UndoConvertToPrefab() override;

    void Execute() override;

private:
    unsigned long long m_objectId;
    std::shared_ptr<UndoAssetOperation> m_createdFile;
};
