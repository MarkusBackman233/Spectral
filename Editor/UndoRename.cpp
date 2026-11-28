#include "UndoRename.h"
#include "GameObject.h"

UndoRename::UndoRename(const GameObject* object, std::string previousName)
    : m_objectId(object->GetId())
    , m_previousName(std::move(previousName))
{
}

UndoRename::~UndoRename()
{
}

void UndoRename::Execute()
{
    if (GameObject* object = FindGameObject(m_objectId))
    {
        object->SetName(m_previousName);
    }
}
