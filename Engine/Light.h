#pragma once
#include "Vector3.h"
#include "Vector4.h"
#include <array>
#include <cstdint>
#include <algorithm>
#include <cmath>
struct Color {
	uint8_t r;
	uint8_t g;
	uint8_t b;
	uint8_t a;

	Math::Vector4 GetNormalizedColor() const
	{
		Math::Vector4 colorFloat{};
		colorFloat.x = static_cast<float>(r) / 255.0f;
		colorFloat.y = static_cast<float>(g) / 255.0f;
		colorFloat.z = static_cast<float>(b) / 255.0f;
		colorFloat.w = static_cast<float>(a) / 255.0f;
		return colorFloat;
	}

	// Returned by value, the old version returned a pointer to a local array
	std::array<float, 4> GetNormalizedColorArray() const
	{
		return {
			static_cast<float>(r) / 255.0f,
			static_cast<float>(g) / 255.0f,
			static_cast<float>(b) / 255.0f,
			static_cast<float>(a) / 255.0f
		};
	}
};
struct Light
{
	enum class LightType
	{
		Point,
		Directional,
		Spot,
	};
	LightType Type;

	Color Color;
	float Attenuation;

	// Spot cone in degrees, full strength inside the inner angle and fading out to the outer angle
	float InnerConeAngle = 25.0f;
	float OuterConeAngle = 35.0f;

	// Point and spot lights only, the directional sun always has its own shadow map.
	// On by default, a light without a shadow map shines through walls
	bool CastShadows = true;

	// Point and spot lights: ends the light here when above 0, nearer than the attenuation's own reach (particle
	// lights, Unreal's light radius)
	float Range = 0.0f;

	// Point and spot lights end here. Attenuation / distance^2 is too dark to see past it (below 0.005),
	// the lighting fades to exactly zero at this distance and the shadow map reaches as far
	float GetRange() const
	{
		const float reach = std::clamp(std::sqrt(std::max(Attenuation, 0.0f) / 0.005f), 1.0f, 2000.0f);
		return Range > 0.0f ? std::min(reach, std::max(Range, 0.1f)) : reach;
	}

	Math::Vector3 Position;
	Math::Vector3 Direction;
};