#pragma once
#include "Undo.h"

// Several actions undone together with one Ctrl+Z, e.g. every object of a duplicated selection
class UndoGroup :
    public Undo
{
public:
    UndoGroup(std::vector<std::shared_ptr<Undo>> actions);
    ~UndoGroup() override;

    void Execute() override;

private:
    std::vector<std::shared_ptr<Undo>> m_actions;
};
