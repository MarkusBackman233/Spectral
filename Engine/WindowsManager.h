#pragma once
#include <Windows.h>
#include "Vector2.h"

#include <functional>

class WindowsManager
{
public:
	HRESULT CreateDesktopWindow();
	HWND GetWindowHandle() const;
	HINSTANCE GetWinInstance() const;

	Math::Vector2 GetWindowSize();

	static void CreateWindowsLoop(const std::function<void()>& functionBody);

private:
	// Keys, mouse buttons and losing focus, true when the message was one of them. Only the main window's: the
	// InputManager is the game's input, the editor's other OS windows (prefab editor) use ImGui's input
	static bool HandleInputMessage(UINT uMsg, WPARAM wParam);

	static LRESULT CALLBACK StaticWindowProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

	static HINSTANCE gInstance;
	static HWND gWindowHandle;
};

