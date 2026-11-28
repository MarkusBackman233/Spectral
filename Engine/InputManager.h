#pragma once
#include "pch.h"
#include "Vector2.h"
#include "InputIds.h"

class InputManager
{
public:
	enum KeyState : uint8_t
	{
		Inactive,
		Pressed,
		Released,
		Held,
	};

	static InputManager* GetInstance() {
		static InputManager instance;
		return &instance;
	}

	InputManager();
	void Update();
	void RegisterInput(InputId key, KeyState keyState);
	void RegisterMousePosition(const Math::Vector2& mousePosition);
	// Wheel notches, positive away from the user
	void RegisterMouseWheel(float notches);
	void ClearInputs();
	// Off: nothing is held or pressed and the mouse doesn't move, from the next Update. The editor turns the game's
	// input off while the game plays in its viewport panel and another panel has focus
	void SetEnabled(bool enabled) { m_enabled = enabled; }
	bool IsEnabled() const { return m_enabled; }

	Math::Vector2 GetMouseMovement() const;
	// Wheel notches turned during the last frame
	float GetMouseWheel() const { return m_mouseWheelLastFrame; }

	bool GetKeyPressed(const std::string& key);
	bool GetKeyReleased(const std::string& key);
	bool GetKeyHeld(const std::string& key);

	bool GetInternalKeyPressed(InputId key);
	bool GetInternalKeyReleased(InputId key);
	bool GetInternalKeyHeld(InputId key);

private:


	InputId ProccesKeyString(const std::string& key);

	void CreateStringToKeyMap();

	KeyState GetKeyState(InputId key);

	Math::Vector2 m_mouseMovementDelta;
	Math::Vector2 m_mouseMovementDeltaLastFrame;
	float m_mouseWheel = 0.0f;
	float m_mouseWheelLastFrame = 0.0f;
	bool m_enabled = true;
	
	std::unordered_map<std::string, InputId> m_stringToKeyChar;

	// These are raw input from the winapi proc
	std::unordered_map<InputId, KeyState> m_bufferedKeyStates;
	// Keys pressed and released between two updates, released on the next update so the press isn't lost
	std::vector<InputId> m_pendingReleases;

	// These have been processed in the update loop and are the ones that actually are read from GetKey functions
	std::unordered_map<InputId, KeyState> m_updatedKeyStates;
};

