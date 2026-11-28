#pragma once
#include "Undo.h"
#include <memory>

class Prefab;

// Links an unpacked object to its prefab again, it is rebuilt from the prefab so edits made after unpacking are dropped
class UndoUnpackPrefab :
    public Undo
{
public:
    UndoUnpackPrefab(unsigned long long objectId, std::shared_ptr<Prefab> prefab);
    ~UndoUnpackPrefab() override;

    void Execute() override;

private:
    unsigned long long m_objectId;
    std::shared_ptr<Prefab> m_prefab;
};
