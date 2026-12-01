#include "ObjectSelector.h"
#include "GameObject.h"
#include "iInput.h"
#include "Matrix.h"
#include "ObjectManager.h"
#include "EditorUtils.h"

#include "Intersection.h"
#include "MeshComponent.h"
#include "ArmIKComponent.h"
#include "RopeComponent.h"
#include "TerrainComponent.h"
#include "BrushComponent.h"
#include "LightComponent.h"
#include "Editor.h"
#include "UndoTransform.h"
#include "AudioSourceComponent.h"
#include "UndoDeleteGameObject.h"
#include "UndoCreateGameObject.h"
#include "UndoGroup.h"
#include "Model.h"
#include "UndoComponent.h"
#include "iRender.h"
#include "src/IMGUI/ImGuizmo.h"
using namespace Spectral;

void ObjectSelector::SetSelectedGameObject(GameObject* gameObject)
{
    m_selectedGameObjects.clear();
    if (gameObject)
    {
        m_selectedGameObjects.push_back(gameObject);
    }
}

void ObjectSelector::AddSelectedGameObject(GameObject* gameObject)
{
    // ImGui's input: the engine's (InputManager) belongs to the game and only comes from the main window, the prefab
    // editor's OS window uses this code too
    if (!ImGui::GetIO().KeyCtrl)
    {
        SetSelectedGameObject(gameObject);
        return;
    }
    if (IsAnyParentSelected(gameObject))
    {
        return;
    }
    if (IsGameObjectSelected(gameObject))
    {
        RemoveSelectedGameObject(gameObject);
        return;
    }
    DeselectAllChildren(gameObject);
    m_selectedGameObjects.push_back(gameObject);
}

void ObjectSelector::RemoveSelectedGameObject(GameObject* gameObject)
{
    auto it = std::find_if(m_selectedGameObjects.begin(), m_selectedGameObjects.end(),
        [&](GameObject* p) { return p->GetId() == gameObject->GetId(); });
    if (it != m_selectedGameObjects.end())
    {
        m_selectedGameObjects.erase(it);
    }
}

bool ObjectSelector::IsGameObjectSelected(GameObject* gameObject)
{
    for (auto* selectedGameObject : m_selectedGameObjects)
    {
        if (selectedGameObject == gameObject)
        {
            return true;
        }
    }
    return false;
}

bool ObjectSelector::IsAnyParentSelected(GameObject* gameObject)
{
    if (gameObject->GetParent() == nullptr)
    {
        return false;
    }

    for (auto* selectedGameObject : GetSelectedGameObjects())
    {
        if (gameObject->GetParent()->GetId() == selectedGameObject->GetId())
        {
            return true;
        }
    }
    return IsAnyParentSelected(gameObject->GetParent());
}

void ObjectSelector::DeselectAllChildren(GameObject* gameObject)
{
    for (GameObject* child : gameObject->GetChildren())
    {
        DeselectAllChildren(child);
        RemoveSelectedGameObject(child);
    }
}

void ObjectSelector::AddToSelection(GameObject* gameObject)
{
    // A child of a selected object moves with it already, a selected parent replaces its selected children
    if (IsAnyParentSelected(gameObject))
    {
        return;
    }
    RemoveSelectedGameObject(gameObject);
    DeselectAllChildren(gameObject);
    m_selectedGameObjects.push_back(gameObject); // the last one is the active object
}

void ObjectSelector::ToggleSelected(GameObject* gameObject)
{
    if (IsGameObjectSelected(gameObject))
    {
        RemoveSelectedGameObject(gameObject);
    }
    else
    {
        AddToSelection(gameObject);
    }
}

void ObjectSelector::DeleteSelected(Editor* editor)
{
    // The root of the prefab being edited can not be deleted, nor parts of a prefab instance (delete the whole instance)
    auto* prefabEditor = editor->GetPrefabEditor();
    m_selectedGameObjects.erase(std::remove_if(m_selectedGameObjects.begin(), m_selectedGameObjects.end(),
        [prefabEditor, editor](GameObject* gameObject) { return prefabEditor->IsRoot(gameObject) || editor->IsTransformLocked(gameObject); }), m_selectedGameObjects.end());
    if (m_selectedGameObjects.empty())
    {
        return;
    }
    m_transformBefore.clear();
    editor->AddUndoAction(std::make_unique<UndoDeleteGameObject>(m_selectedGameObjects));

    for (GameObject* gameObject : m_selectedGameObjects)
    {
        ObjectManager::GetInstance()->Destroy(gameObject);
    }
    m_selectedGameObjects.clear();
}

void ObjectSelector::DuplicateSelected(Editor* editor)
{
    auto previouslySelectedGameObjects = m_selectedGameObjects;
    m_selectedGameObjects.clear();
    std::vector<std::shared_ptr<Undo>> createdObjects;
    for (GameObject* gameObject : previouslySelectedGameObjects)
    {
        if (editor->IsTransformLocked(gameObject))
        {
            continue;
        }
        auto duplicateGameObject = ObjectManager::GetInstance()->CreateObject(gameObject->GetName());
        EditorUtils::DuplicateGameObject(duplicateGameObject, gameObject);
        if (gameObject->GetParent())
        {
            duplicateGameObject->SetParent(gameObject->GetParent());
            duplicateGameObject->SetParentBone(gameObject->GetParentBone());
        }
        createdObjects.push_back(std::make_shared<UndoCreateGameObject>(duplicateGameObject));
        AddToSelection(duplicateGameObject);
    }
    if (!createdObjects.empty())
    {
        editor->AddUndoAction(std::make_shared<UndoGroup>(std::move(createdObjects)));
    }
}

void ObjectSelector::HandleSelectedGameObject(Editor* editor)
{

    // Delete and Ctrl+D in the asset browser are for assets, and not while typing (Delete in a name field). The scene
    // and the prefab editor both get here, the one whose window has focus takes the keys
    const bool shortcutsAllowed = !ImGui::GetIO().WantTextInput && !editor->GetAssetBrowser()->IsFocused() && editor->HasKeyboardFocus();
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && shortcutsAllowed)
    {
        DeleteSelected(editor);
        return;
    }
    if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && !ImGui::IsMouseDown(ImGuiMouseButton_Right) && shortcutsAllowed)
    {
        DuplicateSelected(editor);
    }

    if (m_selectedGameObjects.empty())
    {
        return;
    }
    // Parts of a prefab instance can be looked at but not moved
    if (editor->IsTransformLocked(SelectedGameObject()))
    {
        return;
    }
    if (HandleSelectedBone(editor))
    {
        return;
    }

    std::vector<std::pair<GameObject*, Math::Matrix>> tempChildObjects;

    auto selectedGameObjectInverseMatrix = SelectedGameObject()->GetWorldMatrix().GetInverse();

    for (auto* selectedGameObject : GetSelectedGameObjects())
    {
        if (selectedGameObject->GetId() != SelectedGameObject()->GetId() && IsAnyParentSelected(selectedGameObject) == false && !editor->IsTransformLocked(selectedGameObject))
        {
            Math::Matrix localMatrix = selectedGameObject->GetWorldMatrix() * selectedGameObjectInverseMatrix;

            tempChildObjects.emplace_back(selectedGameObject, localMatrix);
        }
    }
    auto objectMatrix = SelectedGameObject()->GetWorldMatrix();
    if (editor->EditTransform(objectMatrix))
    {
        SelectedGameObject()->SetWorldMatrix(objectMatrix);
    }
    for (auto& [object, localMatrix] : tempChildObjects)
    {
        object->SetWorldMatrix(localMatrix * SelectedGameObject()->GetWorldMatrix());
    }

    if (editor->IsGizmoInUse())
    {
        m_gizmoWasUsed = true;
    }
    else if (m_gizmoWasUsed)
    {
        m_gizmoWasUsed = false;
        editor->AddUndoAction(std::make_unique<UndoTransform>(m_transformBefore));
    }
    else
    {
        m_transformBefore.clear();
        for (GameObject* gameOjbect : m_selectedGameObjects)
        {
            m_transformBefore.emplace_back(gameOjbect, gameOjbect->GetWorldMatrix());
        }
    }
}

bool ObjectSelector::HandleSelectedBone(Editor* editor)
{
    GameObject* selected = SelectedGameObject();
    auto meshComponent = selected->GetComponentOfType<MeshComponent>();
    // A newly selected object is always moved as a whole first
    auto armIK = selected->GetComponentOfType<ArmIKComponent>();
    auto rope = selected->GetComponentOfType<RopeComponent>();
    if (selected != m_boneEditObject)
    {
        m_boneEditObject = selected;
        m_boneEditState.clear();
        if (rope)
        {
            rope->SetEditedHandle(RopeComponent::HandleNone);
        }
        if (meshComponent)
        {
            meshComponent->SetSelectedBone(-1);
        }
        if (armIK)
        {
            armIK->SetEditedTarget(-1);
        }
        return false;
    }
    // "Move Target" of an arm IK target takes the gizmo over
    Math::Matrix targetWorld;
    if (armIK && armIK->GetEditedTarget() >= 0 && m_selectedGameObjects.size() == 1 && armIK->GetTargetWorld(armIK->GetEditedTarget(), targetWorld))
    {
        if (editor->EditTransform(targetWorld) && editor->IsGizmoInUse())
        {
            if (m_boneEditState.empty())
            {
                m_boneEditState = UndoComponent::SaveState(armIK.get());
            }
            armIK->SetTargetWorld(armIK->GetEditedTarget(), targetWorld);
        }
        if (!m_boneEditState.empty() && !editor->IsGizmoInUse())
        {
            editor->AddUndoAction(UndoComponent::Changed(selected, armIK.get(), m_boneEditState));
            m_boneEditState.clear();
        }
        return true;
    }
    // "Move Start" / "Move End" of a rope: the gizmo moves that end (a point, translation only)
    if (rope && rope->GetEditedHandle() != RopeComponent::HandleNone && m_selectedGameObjects.size() == 1)
    {
        Math::Matrix handleWorld = Math::Matrix::MakeTranslation(rope->GetHandleWorld(rope->GetEditedHandle()));
        if (editor->EditTransform(handleWorld, true) && editor->IsGizmoInUse())
        {
            if (m_boneEditState.empty())
            {
                m_boneEditState = UndoComponent::SaveState(rope.get());
            }
            rope->SetHandleWorld(rope->GetEditedHandle(), handleWorld.GetPosition());
        }
        if (!m_boneEditState.empty() && !editor->IsGizmoInUse())
        {
            editor->AddUndoAction(UndoComponent::Changed(selected, rope.get(), m_boneEditState));
            m_boneEditState.clear();
        }
        return true;
    }
    if (!meshComponent || !meshComponent->GetMesh() || meshComponent->GetSelectedBone() < 0 || m_selectedGameObjects.size() != 1)
    {
        return false;
    }

    const auto& nodes = meshComponent->GetMesh()->m_skeleton.Nodes;
    const int32_t selectedBone = meshComponent->GetSelectedBone();
    const Math::Matrix worldMatrix = selected->GetWorldMatrix();
    Math::Matrix boneMatrix;
    if (!meshComponent->GetBoneModelMatrix(selectedBone, boneMatrix))
    {
        meshComponent->SetSelectedBone(-1);
        return false;
    }

    const Math::Vector4 boneColor(0.4f, 0.8f, 1.0f, 1.0f);
    const Math::Vector4 selectedColor(1.0f, 0.75f, 0.25f, 1.0f);
    for (size_t i = 0; i < nodes.size(); i++)
    {
        Math::Matrix nodeMatrix, parentMatrix;
        if (nodes[i].Parent >= 0 && meshComponent->GetBoneModelMatrix(static_cast<int32_t>(i), nodeMatrix) && meshComponent->GetBoneModelMatrix(nodes[i].Parent, parentMatrix))
        {
            const bool highlighted = static_cast<int32_t>(i) == selectedBone || nodes[i].Parent == selectedBone;
            Render::DrawLine((parentMatrix * worldMatrix).GetPosition(), (nodeMatrix * worldMatrix).GetPosition(), highlighted ? selectedColor : boneColor);
        }
    }

    Math::Matrix boneWorldMatrix = boneMatrix * worldMatrix;
    if (editor->EditTransform(boneWorldMatrix) && editor->IsGizmoInUse())
    {
        if (m_boneEditState.empty())
        {
            m_boneEditState = UndoComponent::SaveState(meshComponent.get());
        }
        meshComponent->SetBoneModelMatrix(selectedBone, boneWorldMatrix * worldMatrix.GetInverse());
    }
    if (!m_boneEditState.empty() && !editor->IsGizmoInUse())
    {
        editor->AddUndoAction(UndoComponent::Changed(selected, meshComponent.get(), m_boneEditState));
        m_boneEditState.clear();
    }
    return true;
}

void ObjectSelector::HandleRaycastSelection(bool requireClick)
{
    if ((requireClick && !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) || !EditorUtils::IsCursorInViewport())
    {
        return;
    }

    // Viewport icons (lights, cameras...) are on top of everything
    if (GameObject* iconObject = Editor::GetInstance()->PickViewportIcon(ImGui::GetMousePos()))
    {
        AddSelectedGameObject(iconObject);
        return;
    }

    Math::Vector3 rayOrigin, rayDirection;
    if (!EditorUtils::CursorToWorldDirection(rayOrigin, rayDirection))
        return;

    float minDistance = std::numeric_limits<float>::max();
    GameObject* currentClosest = nullptr;

    for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (!object->IsActive() || object->GetName().rfind("__", 0) == 0)
        {
            continue;
        }
        if (auto meshComponent = object->GetComponentOfType<MeshComponent>(); meshComponent && meshComponent->GetMesh())
        {
            float distance = std::numeric_limits<float>::max();

            if (CheckModelRayOverlap(meshComponent->GetMesh()->m_root, object->GetWorldMatrix(), rayOrigin, rayDirection, distance))
            {
                if (distance < minDistance)
                {
                    minDistance = distance;
                    currentClosest = object.get();
                }
            }

        }
        else if (auto brushComponent = object->GetComponentOfType<BrushComponent>())
        {
            float distance = 0.0f;
            int solid = -1, face = -1;
            if (brushComponent->Raycast(rayOrigin, rayDirection, distance, solid, face) && distance < minDistance)
            {
                minDistance = distance;
                currentClosest = object.get();
            }
        }
        else if (auto terrainComponent = object->GetComponentOfType<TerrainComponent>())
        {
            float distance = std::numeric_limits<float>::max();
            if (terrainComponent->Raycast(rayOrigin, rayDirection, std::min(minDistance, 5000.0f), distance) && distance < minDistance)
            {
                minDistance = distance;
                currentClosest = object.get();
            }
        }

    }

    if (currentClosest == nullptr)
    {
        SetSelectedGameObject(nullptr);
        return;
    }

    auto objectToSelect = ImGui::GetIO().KeyAlt ? currentClosest : currentClosest->GetRootGameObject();
    AddSelectedGameObject(objectToSelect);
}

void ObjectSelector::ReplaceObjectReferences(const std::unordered_map<GameObject*, GameObject*>& replacements)
{
    for (GameObject*& selected : m_selectedGameObjects)
    {
        auto it = replacements.find(selected);
        if (it != replacements.end())
        {
            selected = it->second;
        }
    }
    m_selectedGameObjects.erase(std::remove(m_selectedGameObjects.begin(), m_selectedGameObjects.end(), nullptr), m_selectedGameObjects.end());
    // Only used while the gizmo is held
    m_transformBefore.clear();
    m_gizmoWasUsed = false;
    if (replacements.count(m_boneEditObject))
    {
        m_boneEditObject = nullptr;
        m_boneEditState.clear();
    }
}

bool ObjectSelector::CheckModelRayOverlap(const SubMesh& subMesh, const Math::Matrix& matrix, const Math::Vector3& origin, const Math::Vector3& direction, float& distance)
{
    bool hit = false;
    if (subMesh.m_mesh)
    {
        float d = FLT_MAX;

        if (Intersection::MeshTriangles(subMesh.m_mesh.get(), subMesh.m_localMatrix * matrix, origin, direction, d))
        {
            distance = std::min(distance, d);
            hit = true;
        }
    }

    for (auto& child : subMesh.m_submeshes)
    {
        if (CheckModelRayOverlap(child, matrix, origin, direction, distance))
        {
            hit = true;
        }
    }

    return hit;
}
