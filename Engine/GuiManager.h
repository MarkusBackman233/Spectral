#pragma once
#include "pch.h"
#include "Vector2.h"
#include "Vector4.h"
#include "Windows.h"
#include <array>

struct ID3D11Device;
struct ID3D11DeviceContext;

class GuiManager
{
public:
	GuiManager();

	void CreateResources(ID3D11Device* device, HWND hwnd, ID3D11DeviceContext* context);


	void Text(const std::string& text, const Math::Vector2& position);
	void Text(const std::string& text, const Math::Vector2& position, const Math::Vector4& color, float scale);
	void Rect(const Math::Vector2& position, const Math::Vector2& size, const Math::Vector4& color, float rounding = 0.0f);
	void RectOutline(const Math::Vector2& position, const Math::Vector2& size, const Math::Vector4& color, float thickness, float rounding = 0.0f);
	// Two color gradient, left to right when horizontal otherwise top to bottom
	void RectGradient(const Math::Vector2& position, const Math::Vector2& size, const Math::Vector4& colorA, const Math::Vector4& colorB, bool horizontal);
	void Line(const Math::Vector2& start, const Math::Vector2& end, const Math::Vector4& color, float thickness);
	void Triangle(const Math::Vector2& a, const Math::Vector2& b, const Math::Vector2& c, const Math::Vector4& color);
	// A thickness of 0 draws a filled circle
	void Circle(const Math::Vector2& center, float radius, const Math::Vector4& color, float thickness = 0.0f);
	// Angles are in radians, 0 points right and positive goes clockwise on screen
	void Arc(const Math::Vector2& center, float radius, float startAngle, float endAngle, const Math::Vector4& color, float thickness);
	Math::Vector2 GetTextSize(const std::string& text, float scale);
	// Draws and clears the frame's commands over the main window, or into drawList (the editor's viewport panel when
	// the game plays in it)
	void Render(struct ImDrawList* drawList = nullptr);
	// Drops the frame's commands without drawing them
	void ClearCommands() { m_commands.clear(); }

	// Font Awesome baked at a large size for asset browser icons
	struct ImFont* GetIconFont() { return m_iconFont; }

private:
	enum class CommandType : uint8_t
	{
		Text,
		Rect,
		RectOutline,
		RectGradient,
		Line,
		Triangle,
		Circle,
		Arc,
	};

	struct DrawCommand
	{
		CommandType Type;
		std::string Text;
		Math::Vector2 Position;
		Math::Vector2 Size;
		Math::Vector4 Color;
		float Value; // text scale or outline thickness
		float Value2 = 0.0f; // rounding, arc angles
		float Value3 = 0.0f;
		Math::Vector2 Point;
		Math::Vector4 Color2;
	};

	// Text is drawn with the closest pre baked font, measuring has to use the same size
	float ResolveFontSize(float scale) const;

	std::vector<DrawCommand> m_commands;

	std::array<float, 128> m_glyphAdvances{};
	float m_fallbackAdvance = 8.0f;
	float m_lineHeight = 16.0f;
	bool m_hasGlyphCache = false;
	float m_baseFontSize = 16.0f;
	std::vector<struct ImFont*> m_scaledFonts;
	std::vector<float> m_scaledFontSizes;
	struct ImFont* m_iconFont = nullptr;
};
