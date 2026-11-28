#include "UndoDeleteGameObject.h"
#include "GameObject.h"
#include "Matrix.h"
#include "EditorUtils.h"
#include <ObjectManager.h>
#include "PrefabEditor.h"
UndoDeleteGameObject::UndoDeleteGameObject(const std::vector<GameObject*>& undoState)
{
	for (auto& object : undoState)
	{
		GameObject* obj = new GameObject(object->GetId());
		obj->SetName(object->GetName());

		m_undoStates.push_back(obj);
		m_parentIds.push_back(object->GetParent() ? object->GetParent()->GetId() : 0);
		m_parentBones.push_back(object->GetParentBone());

		EditorUtils::DuplicateGameObject(obj, object, false);
	}
}

UndoDeleteGameObject::~UndoDeleteGameObject()
{
	for (GameObject* gameObject : m_undoStates)
	{
		DestroyGameObject(gameObject);
	}
}
void UndoDeleteGameObject::DestroyGameObject(GameObject* gameObject)
{
	for (size_t i = 0; i < gameObject->GetChildren().size(); i++)
	{
		DestroyGameObject(gameObject->GetChildren()[i]);
	}

	delete gameObject;
}

void UndoDeleteGameObject::Execute()
{
	for (size_t i = 0; i < m_undoStates.size(); i++)
	{
		GameObject* gameObject = m_undoStates[i];
		auto obj = ObjectManager::GetInstance()->CreateObject(gameObject->GetName(), false, gameObject->GetId());
		EditorUtils::DuplicateGameObject(obj, gameObject, true);
		// Back under its parent (an object deleted out of a group stays in the group)
		if (m_parentIds[i] != 0)
		{
			for (const auto& candidate : ObjectManager::GetInstance()->GetGameObjects())
			{
				if (candidate->GetId() == m_parentIds[i] && candidate.get() != obj && !candidate->HasGameObjectInParentHierarchy(obj))
				{
					const Math::Matrix world = obj->GetWorldMatrix();
					obj->SetParent(candidate.get());
					obj->SetParentBone(m_parentBones[i], false);
					obj->SetWorldMatrix(world);
					break;
				}
			}
		}
		// The prefab may have been saved since, a restored instance has to match the current version
		if (obj->IsPrefab())
		{
			PrefabEditor::RebuildInstance(obj, obj->GetPrefab());
		}
	}
}
