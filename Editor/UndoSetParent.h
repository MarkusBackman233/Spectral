#pragma once
#include "Undo.h"
#include <string>
#include <vector>

class GameObject;

namespace Math
{
    class Matrix;
}

class UndoSetParent :
    public Undo
{
public:
    UndoSetParent(const GameObject* object, const GameObject* previousParent);
    ~UndoSetParent() override;

    void Execute() override;

private:
    std::pair<size_t, size_t> m_undoStates;
    std::string m_parentBone;
};

// Objects turned on or off (the hierarchy's eye, the inspector's checkbox, groups), found by id like the other
// object undos because deleting and restoring replaces the objects
class UndoSetEnabled :
    public Undo
{
public:
    UndoSetEnabled(const std::vector<GameObject*>& objects);
    void Execute() override;

private:
    std::vector<std::pair<size_t, bool>> m_states;
};
