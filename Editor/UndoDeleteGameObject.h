#pragma once
#include "Undo.h"
#include <string>
#include <vector>

class GameObject;

namespace Math
{
    class Matrix;
}

class UndoDeleteGameObject :
    public Undo
{
public:
    UndoDeleteGameObject(const std::vector<GameObject*>& undoState);
    ~UndoDeleteGameObject() override;

    void Execute() override;

private:
    void DestroyGameObject(GameObject* gameObject);

    std::vector<GameObject*> m_undoStates;
    // Each object's parent when it was deleted (0 = the scene root) and the bone it followed
    std::vector<unsigned long long> m_parentIds;
    std::vector<std::string> m_parentBones;
};

