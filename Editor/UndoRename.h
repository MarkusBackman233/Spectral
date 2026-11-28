#pragma once
#include "Undo.h"

class UndoRename :
    public Undo
{
public:
    UndoRename(const GameObject* object, std::string previousName);
    ~UndoRename() override;

    void Execute() override;

private:
    unsigned long long m_objectId;
    std::string m_previousName;
};
