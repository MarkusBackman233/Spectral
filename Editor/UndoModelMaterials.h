#pragma once
#include "Undo.h"

class Model;
class DefaultMaterial;

// Restores which materials the slots of a model asset use
class UndoModelMaterials :
    public Undo
{
public:
    UndoModelMaterials(std::shared_ptr<Model> model, std::vector<std::shared_ptr<DefaultMaterial>> previousMaterials);
    ~UndoModelMaterials() override;

    void Execute() override;

private:
    std::weak_ptr<Model> m_model;
    std::vector<std::shared_ptr<DefaultMaterial>> m_previousMaterials;
};
