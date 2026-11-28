#pragma once
#include <array>
#include "Vector4.h"

// Looks applied after the AgX tonemapper, as an ASC CDL on the tonemapped image:
// color = pow(color * Slope + Offset, Power), then Saturation around the luma. Picked in the Scene window
namespace ColorGrading
{
	struct Look
	{
		const char* Name;
		Math::Vector4 Offset;	// xyz
		Math::Vector4 Slope;	// xyz
		Math::Vector4 Power;	// xyz
		float Saturation;
	};

	inline const std::array<Look, 8>& GetLooks()
	{
		static const std::array<Look, 8> looks = { {
			{ "Neutral",     Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f),     Math::Vector4(1.0f, 1.0f, 1.0f, 0.0f),    Math::Vector4(1.0f, 1.0f, 1.0f, 0.0f),    1.0f },
			// The two looks that ship with Blender's AgX
			{ "Punchy",      Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f),     Math::Vector4(1.0f, 1.0f, 1.0f, 0.0f),    Math::Vector4(1.35f, 1.35f, 1.35f, 0.0f), 1.4f },
			{ "Golden",      Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f),     Math::Vector4(1.0f, 0.9f, 0.5f, 0.0f),    Math::Vector4(0.8f, 0.8f, 0.8f, 0.0f),    1.3f },
			{ "Warm",        Math::Vector4(0.01f, 0.0f, -0.01f, 0.0f),  Math::Vector4(1.06f, 1.0f, 0.9f, 0.0f),   Math::Vector4(1.05f, 1.05f, 1.05f, 0.0f), 1.1f },
			{ "Cool",        Math::Vector4(-0.01f, 0.0f, 0.015f, 0.0f), Math::Vector4(0.92f, 0.98f, 1.06f, 0.0f), Math::Vector4(1.05f, 1.05f, 1.05f, 0.0f), 0.95f },
			{ "Bleach",      Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f),     Math::Vector4(1.05f, 1.05f, 1.05f, 0.0f), Math::Vector4(1.25f, 1.25f, 1.25f, 0.0f), 0.55f },
			{ "Toxic",       Math::Vector4(-0.01f, 0.01f, -0.02f, 0.0f), Math::Vector4(0.9f, 1.02f, 0.82f, 0.0f), Math::Vector4(1.15f, 1.1f, 1.2f, 0.0f),  0.8f },
			{ "Noir",        Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f),     Math::Vector4(1.0f, 1.0f, 1.0f, 0.0f),    Math::Vector4(1.3f, 1.3f, 1.3f, 0.0f),    0.0f },
		} };
		return looks;
	}
}
