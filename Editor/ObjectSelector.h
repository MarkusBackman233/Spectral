#pragma once
#include <vector>
#include <string>
#include <unordered_map>
#include "Matrix.h"

namespace Math
{
	class Matrix;
	class Vector3;
}


class GameObject;
class Editor;

struct SubMesh;

class ObjectSelector
{
public:
	GameObject* SelectedGameObject() { return m_selectedGameObjects.empty() ? nullptr : m_selectedGameObjects[m_selectedGameObjects.size() - 1]; }
	std::vector<GameObject*>& GetSelectedGameObjects() { return m_selectedGameObjects; }
	void SetSelectedGameObject(GameObject* gameObject);
	void AddSelectedGameObject(GameObject* gameObject);
	void RemoveSelectedGameObject(GameObject* gameObject);
	bool IsGameObjectSelected(GameObject* gameObject);
	bool IsAnyParentSelected(GameObject* gameObject);
	void DeselectAllChildren(GameObject* gameObject);
	// Adds to the selection and makes it the active object, regardless of the keys held
	void AddToSelection(GameObject* gameObject);
	void ToggleSelected(GameObject* gameObject);
	// Delete and Ctrl+D, with undo
	void DeleteSelected(Editor* editor);
	void DuplicateSelected(Editor* editor);
	void HandleSelectedGameObject(Editor* editor);
	// requireClick is false when the caller already decided this is a click, e.g. on mouse release
	void HandleRaycastSelection(bool requireClick = true);
	// See Editor::ReplaceObjectReferences
	void ReplaceObjectReferences(const std::unordered_map<GameObject*, GameObject*>& replacements);
private:
	bool m_gizmoWasUsed = false;
	std::vector<GameObject*> m_selectedGameObjects;
	// Transforms from before the gizmo was grabbed, for its undo action
	std::vector<std::pair<GameObject*, Math::Matrix>> m_transformBefore;

	// Shows the gizmo for the bone picked in the mesh component editor, false when the object itself is moved
	bool HandleSelectedBone(Editor* editor);
	GameObject* m_boneEditObject = nullptr;
	// Component state from before the bone gizmo was grabbed, empty while it is not used
	std::string m_boneEditState;


	bool CheckModelRayOverlap(const SubMesh& subMesh, const Math::Matrix& matrix, const Math::Vector3& origin, const Math::Vector3& direction, float& distance);

};

