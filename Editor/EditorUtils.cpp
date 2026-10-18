#include "EditorUtils.h"
#include "Matrix.h"
#include "GameObject.h"
#include "ComponentFactory.h"
#include "ObjectManager.h"
#include "src/IMGUI/ImGuizmo.h"
#include "iRender.h"
#include "Vector2.h"
#include "Editor.h"

void EditorUtils::DuplicateGameObject(GameObject* duplicate, GameObject* source, bool createViaObjectManager /*= true*/, bool duplicateId /*= false*/)
{
    for (GameObject* child : source->GetChildren())
    {
        GameObject* duplicateGameObject = nullptr;

        if (createViaObjectManager)
        {
            duplicateGameObject = ObjectManager::GetInstance()->CreateObject(child->GetName(), false, duplicateId ? child->GetId() : 0);
        }
        else
        {
            duplicateGameObject = new GameObject(child->GetId());
            duplicateGameObject->SetName(child->GetName());
        }


        duplicateGameObject->SetParent(duplicate);
        DuplicateGameObject(duplicateGameObject, child, createViaObjectManager);
    }
    for (const auto& component : source->GetComponents())
    {
        duplicate->AddComponent(ComponentFactory::CreateComponent(duplicate, component->GetComponentType(), component, createViaObjectManager));
    }
    duplicate->SetWorldMatrixNoUpdate(source->GetWorldMatrix());
    duplicate->SetLocalMatrixNoUpdate(source->GetLocalMatrix());
    duplicate->SetPrefab(source->GetPrefab());
}

void EditorUtils::DecomposeMatrix(const Math::Matrix& matrix, Math::Vector3& position, Math::Vector3& rotation, Math::Vector3& scale)
{
    ImGuizmo::DecomposeMatrixToComponents(matrix.Data(), position.Data(), rotation.Data(), scale.Data());
}

void EditorUtils::RecomposeMatrix(Math::Matrix& matrix, const Math::Vector3& position, const Math::Vector3& rotation, const Math::Vector3& scale)
{
    ImGuizmo::RecomposeMatrixFromComponents(position.Data(), rotation.Data(), scale.Data(), matrix.Data());
}

bool EditorUtils::CursorToWorldDirection(Math::Vector3& origin, Math::Vector3& direction)
{
    auto viewProj = Render::GetViewMatrix() * Render::GetProjectionMatrix();

    auto mousePos = ImGui::GetMousePos();
    mousePos.x -= Render::GetViewportPosition().x;
    mousePos.y -= Render::GetViewportPosition().y;

    auto windowSize = Render::GetViewportSizef();

    if (mousePos.x < 0 || mousePos.x > windowSize.x ||
        mousePos.y < 0 || mousePos.y > windowSize.y)
    {
        return false;
    }

    // NDC space
    float ndcX = (2.0f * mousePos.x) / windowSize.x - 1.0f;
    float ndcY = 1.0f - (2.0f * mousePos.y) / windowSize.y;

    // REVERSE-Z FIX:
    // near = 1, far = 0
    Math::Vector4 nearPoint(ndcX, ndcY, 1.0f, 1.0f);
    Math::Vector4 farPoint(ndcX, ndcY, 0.0f, 1.0f);

    Math::Matrix inverseViewProj = viewProj.GetInverse();

    Math::Vector4 worldNear = nearPoint.Transform(inverseViewProj);
    Math::Vector4 worldFar = farPoint.Transform(inverseViewProj);

    // perspective divide
    worldNear /= worldNear.w;
    worldFar /= worldFar.w;

    origin = Math::Vector3(worldNear.x, worldNear.y, worldNear.z);
    direction = (Math::Vector3(worldFar.x, worldFar.y, worldFar.z) - origin).GetNormal();

    return true;
}

bool EditorUtils::IsCursorInViewport()
{
    
    return !ImGuizmo::IsOver() && Editor::GetInstance()->IsViewportHovered();
}

