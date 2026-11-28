#include "Undo.h"
#include "GameObject.h"
#include <ObjectManager.h>

Undo::~Undo()
{

}

GameObject* Undo::FindGameObject(unsigned long long id)
{
	for (auto& object : ObjectManager::GetInstance()->GetGameObjects())
	{
		if (object->GetId() == id)
		{
			return object.get();
		}
	}
	return nullptr;
}