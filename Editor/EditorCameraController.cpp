#include "EditorCameraController.h"
#include "Camera.h"
#include "iInput.h"
#include "iRender.h"
#include "src/IMGUI/imgui.h"

using namespace Math;

EditorCameraController::EditorCameraController() 
    : m_yaw(0.0f)
    , m_pitch(0.0f)
    , m_mouseSensitivity(0.004f)
{
}

void EditorCameraController::Update(float deltaTime, bool acceptInput)
{
    if (acceptInput)
    {
        HandleRotation();
        HandleTranslation(deltaTime);
    }
    HandleCamera();
}

void EditorCameraController::HandleTranslation(float deltaTime)
{
    if (!IsRightMouseHeld())
    {
        return;
    }

    const float speed = IsKeyHeld(InputId::Shift) ? m_speed * 2.0f : m_speed;

    const Vector3 up(0.0f, 1.0f, 0.0f);
    const Vector3 left = m_matrix.GetLeft();
    const Vector3 front = up.Cross(left);

    Vector3 moveDirection(0.0f);
    if (IsKeyHeld(InputId::W)) moveDirection += front;
    if (IsKeyHeld(InputId::S)) moveDirection -= front;
    if (IsKeyHeld(InputId::A)) moveDirection += left;
    if (IsKeyHeld(InputId::D)) moveDirection -= left;
    if (IsKeyHeld(InputId::Space) || IsKeyHeld(InputId::Q)) moveDirection += up;
    if (IsKeyHeld(InputId::Control) || IsKeyHeld(InputId::Z)) moveDirection -= up;

    if (moveDirection.Length() > 0.1f)
    {
        m_matrix.SetPosition(m_matrix.GetPosition() + moveDirection.GetNormal() * speed * deltaTime);
    }
}

void EditorCameraController::HandleCamera()
{
    m_matrix = Matrix::MakeRotationXYZAndTranslate(Vector3(m_pitch, m_yaw, 0.0f), m_matrix.GetPosition());
    Render::GetCamera()->GetWorldMatrix() = m_matrix;
}

void EditorCameraController::HandleRotation()
{
    const float halfPi = 1.57f;
    Math::Vector2 mouseMovement = Input::GetMouseMovement() * m_mouseSensitivity;
    if (m_useImGuiInput)
    {
        mouseMovement = Math::Vector2(ImGui::GetIO().MouseDelta.x, ImGui::GetIO().MouseDelta.y) * m_mouseSensitivity;
    }
    if (IsRightMouseHeld())
    {
        m_pitch = std::clamp(m_pitch + mouseMovement.y, -halfPi, halfPi);
        m_yaw -= mouseMovement.x;
    }
}

bool EditorCameraController::IsRightMouseHeld() const
{
    return m_useImGuiInput ? ImGui::IsMouseDown(ImGuiMouseButton_Right) : Input::GetKeyHeld(InputId::Mouse2);
}

bool EditorCameraController::IsKeyHeld(InputId key) const
{
    if (!m_useImGuiInput)
    {
        return Input::GetKeyHeld(key);
    }
    switch (key)
    {
    case InputId::W:       return ImGui::IsKeyDown(ImGuiKey_W);
    case InputId::S:       return ImGui::IsKeyDown(ImGuiKey_S);
    case InputId::A:       return ImGui::IsKeyDown(ImGuiKey_A);
    case InputId::D:       return ImGui::IsKeyDown(ImGuiKey_D);
    case InputId::Q:       return ImGui::IsKeyDown(ImGuiKey_Q);
    case InputId::Z:       return ImGui::IsKeyDown(ImGuiKey_Z);
    case InputId::Space:   return ImGui::IsKeyDown(ImGuiKey_Space);
    case InputId::Shift:   return ImGui::GetIO().KeyShift;
    case InputId::Control: return ImGui::GetIO().KeyCtrl;
    default:               return false;
    }
}

Matrix& EditorCameraController::GetWorldMatrix()
{
    return m_matrix;
}

void EditorCameraController::LookAt(const Vector3& position, const Vector3& target)
{
    const Vector3 delta = target - position;
    if (delta.LengthSquared() < 1e-8f)
    {
        return;
    }
    // Inverse of the pitch then yaw rotation HandleCamera builds, its front is (-cos p sin y, -sin p, cos p cos y)
    const Vector3 direction = delta.GetNormal();
    m_pitch = std::clamp(-std::asin(std::clamp(direction.y, -1.0f, 1.0f)), -1.57f, 1.57f);
    m_yaw = std::atan2(-direction.x, direction.z);
    m_matrix.SetPosition(position);
    HandleCamera();
}