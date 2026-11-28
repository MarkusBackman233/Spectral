#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include "Vector4.h"
#include <memory>
#include <vector>

struct Light;

class Scene
{
public:
	struct LightingSettings
	{
		Math::Vector4 AmbientLight;
		Math::Vector4 FogColor;

		float SSAORadius;
		float SSAOIntensity;
		float SSAOBias;

		// Screen space reflections, intensity 0 turns them off
		float SSRIntensity;
		float SSRMaxDistance;
		float SSRThickness;

		// Tonemapping and bloom (Tonemapper, Bloom)
		float ExposureEV;			// stops, 0 = unchanged, +1 = twice as bright
		float EditorExposureEV;		// stops added to the editor camera's view while the game isn't playing
		float BloomIntensity;		// how much of the blurred image is added on top, 0 = off
		float BloomThreshold;		// only brighter parts glow, 0 = everything (physically based bloom)
		int Tonemapper;				// 0 = AgX, 1 = clamp (what the engine did before)
		int LookPreset;				// index into ColorGrading::GetLooks(), -1 = custom
		Math::Vector4 LookOffset;	// ASC CDL applied after the tonemapper, xyz
		Math::Vector4 LookSlope;
		Math::Vector4 LookPower;
		float LookSaturation;

		float ShadowCameraSize;
		float NearDepth;
		float FarDepth;
		float CameraDistance;
		// Sun shadow cascades (the four values above are from the old single shadow map, no longer used)
		float ShadowDistance;		// shadows end here, from the camera
		float ShadowCascadeSplit;	// 0 = cascades of even length, 1 = each one twice as far (logarithmic)
		float gamma;

		// Weather, read by the vegetation shaders (Spectral.hlsli Wind*/Weather* helpers) and the terrain's grass
		float WindDirection = 30.0f;	// Degrees around y, the direction the wind blows towards
		float WindStrength = 1.0f;		// 0 = calm, 1 = breeze, 2 = strong wind, 3 = storm
		float WindGustiness = 0.5f;		// How much gusts vary the strength, 0 = steady
		float Wetness = 0.0f;			// Rain: darker, glossier surfaces
		float Snow = 0.0f;				// Snow cover on upward facing surfaces
	};

	Scene();

	void LoadSceneSkybox();

	Light* GetSun();
	LightingSettings& GetLightingSettings() { return m_lightingSettings; }
	std::vector<std::shared_ptr<Light>>& GetLights() { return m_lights; }


	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetIradianceResourceView() { return m_radianceResourceView.Get(); }
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetSpecularResourceView() { return m_specularResourceView.Get(); }
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetSkyboxResourceView() { return m_skyboxResourceView.Get(); }
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetSpecularIntegrationResourceView() { return m_specularIntegrationResourceView.Get(); }

private:
	std::vector<std::shared_ptr<Light>> m_lights;

	LightingSettings m_lightingSettings;

	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_radianceResourceView;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_specularResourceView;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_specularIntegrationResourceView;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_skyboxResourceView;
};

