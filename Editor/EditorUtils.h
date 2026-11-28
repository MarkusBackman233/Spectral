#pragma once
#include "pch.h"
namespace Math
{
	class Matrix;
	class Vector2;
	class Vector3;
};

class GameObject;
struct ID3D11Texture2D;

class EditorUtils
{
public:
	static void DuplicateGameObject(GameObject* duplicate, GameObject* source, bool createViaObjectManager = true, bool duplicateId = false);

	static void DecomposeMatrix(const Math::Matrix& matrix, Math::Vector3& position, Math::Vector3& rotation, Math::Vector3& scale);
	static void RecomposeMatrix(Math::Matrix& matrix, const Math::Vector3& position, const Math::Vector3& rotation, const Math::Vector3& scale);

	static bool CursorToWorldDirection(Math::Vector3& origin, Math::Vector3& direction);

	static bool IsCursorInViewport();

	// Projects a world position to ImGui screen coordinates, false when it is behind the camera or outside the viewport
	static bool WorldToScreen(const Math::Vector3& position, Math::Vector2& screenPosition);

	// Opens the file with the program Windows has registered for it, text files fall back to Notepad
	static void OpenWithDefaultApp(const std::filesystem::path& path, bool isTextFile = false);
	static void ShowInExplorer(const std::filesystem::path& path);

	// Writes a BGRA8 texture (render target or back buffer) to a 32 bit .bmp, for automated tests
	static bool SaveTextureToBitmap(ID3D11Texture2D* texture, const std::filesystem::path& path);
};