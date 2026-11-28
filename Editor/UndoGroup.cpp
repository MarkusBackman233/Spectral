#include "UndoGroup.h"

UndoGroup::UndoGroup(std::vector<std::shared_ptr<Undo>> actions)
    : m_actions(std::move(actions))
{
}

UndoGroup::~UndoGroup()
{
}

void UndoGroup::Execute()
{
    // Reverse order, later actions may depend on earlier ones
    for (auto it = m_actions.rbegin(); it != m_actions.rend(); ++it)
    {
        (*it)->Execute();
    }
}
