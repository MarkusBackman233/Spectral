#pragma once
#include "Matrix.h"
#include "InputIds.h"

class EditorCameraController
{
public:
	EditorCameraController();
	// acceptInput false keeps the camera where it is, another view has the mouse and keys
	void Update(float deltaTime, bool acceptInput = true);
	Math::Matrix& GetWorldMatrix();
	// Moves the camera to position, looking at target
	void LookAt(const Math::Vector3& position, const Math::Vector3& target);

	float m_speed = 15.0f;
	// Reads ImGui's mouse and keys instead of the engine's input, which only comes from the main window (the prefab
	// editor's views are in another OS window)
	bool m_useImGuiInput = false;

private:
	bool IsRightMouseHeld() const;
	bool IsKeyHeld(InputId key) const;
	void HandleRotation();
	void HandleTranslation(float deltaTime);
	void HandleCamera();

	Math::Matrix m_matrix;

	float m_yaw;
	float m_pitch;
	float m_mouseSensitivity;
};

