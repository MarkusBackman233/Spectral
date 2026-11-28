#include "UndoModelMaterials.h"
#include "Model.h"
#include "DefaultMaterial.h"
#include "Thumbnail.h"

UndoModelMaterials::UndoModelMaterials(std::shared_ptr<Model> model, std::vector<std::shared_ptr<DefaultMaterial>> previousMaterials)
    : m_model(model)
    , m_previousMaterials(std::move(previousMaterials))
{
}

UndoModelMaterials::~UndoModelMaterials()
{
}

void UndoModelMaterials::Execute()
{
    auto model = m_model.lock();
    if (!model)
    {
        return;
    }
    model->GetMaterials() = m_previousMaterials;
    model->SetUnsaved();
    ThumbnailManager::RegenerateThumbnail(model.get());
}
