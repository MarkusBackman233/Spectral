#pragma once
#include "PostProcessing.h"
#include <functional>
#include "Vector4.h"
#include "Matrix.h"

class DeferredPipeline;
class SkyboxManager;
class ShadowManager;
class SSAO;
class ReflectionProbeManager;
class IrradianceVolumeManager;
struct Light;
struct ID3D11Device;

class PbrRender :
    public PostProcessing
{
public:
    PbrRender();

	void CreateResources(ID3D11Device* device);

    void Process(
		ID3D11DeviceContext* context, 
		const DeviceResources& deviceResources, 
		const DeferredPipeline& deferredPipeline, 
		const SkyboxManager& skyboxManager, 
		const ShadowManager& shadowManager,
		ID3D11ShaderResourceView* ssao,
		ID3D11ShaderResourceView* reflections,
		const ReflectionProbeManager& reflectionProbes,
		const IrradianceVolumeManager& irradianceVolume,
		// Draws the transparent surfaces, called with the forward lighting bound (Lighting.hlsli, LIGHTING_FORWARD)
		// and the scene's depth buffer
		const std::function<void(ID3D11DeviceContext*)>& drawTransparent = {}
	);

	// While a reflection probe is captured: no SSAO and fog, the frame's lights stay queued for the next face and
	// the real frame. The first bounce also leaves out the ambient light, a room must not be lit by sky it can't see
	enum class CaptureMode
	{
		Off,
		DirectLight,
		WithProbes,
	};
	void SetCaptureMode(CaptureMode mode) { m_captureMode = mode; }
	// A view of another world (the prefab editor's): the scene's reflection probes and GI volume don't light it, the sky does
	void SetIsolated(bool isolated) { m_isolated = isolated; }

	void RenderLight(const Light* light);
	const std::vector<const Light*>& GetLightsToRender() const { return m_lightsToRender; }

	enum RenderMode : uint32_t
	{
		RENDER_MODE_DEFAULT,
		RENDER_MODE_UNLIT,
		RENDER_MODE_LIGHTING,	// grey materials, only the light
		RENDER_MODE_INDIRECT,	// only the diffuse ambient light (GI volume, reflection probes, sky), for finding leaks
	};

	RenderMode m_renderMode = RENDER_MODE_DEFAULT;

private:

	struct LightShaderData
	{
		Math::Vector4 position;
		Math::Vector4 direction;
		Math::Vector4 color;
		Math::Vector4 additionalData; // x = lightType, y = attenuation, z = cos inner cone, w = cos outer cone
		Math::Vector4 shadowData; // x = shadow slot (-1 = none), y = near clip, z = far clip, w = texel size per distance
	};
	struct PixelConstantBuffer
	{
		Math::Matrix viewProjection;
		Math::Matrix lightMatrix;
		Math::Matrix Projection;
		Math::Matrix viewProjectionInverse;
		Math::Matrix ProjectionInverse;

		Math::Vector4 ambientLighting;
		Math::Vector4 fogColor;
		Math::Vector3 cameraPosition;
		uint32_t numLights;
		Math::Vector4 gamma;

		LightShaderData lights[50];
		Math::Matrix spotShadowMatrices[8];

		Math::Vector4 depthParameters;

		Math::Vector4 probeCenters[64];		// xyz = center, ReflectionProbeManager::MaxProbes
		Math::Vector4 probeExtents[64];		// xyz = half size (sphere: x = radius), w = 1 for a sphere
		Math::Vector4 probeData[64];		// x = cube array slot, y = intensity, z = blend distance
		Math::Vector4 probeCaptureOffsets[64];	// xyz = capture point - center, w = 1 for parallax
		Math::Vector4 probeSettings;		// x = probe count, y = 1 to leave out ambient light, z = 1 while capturing a probe

		Math::Vector4 volumeOrigin;		// GI volume: xyz = first probe, w = spacing
		Math::Vector4 volumeCounts;		// xyz = probes per axis, w = 1 when baked
		Math::Vector4 volumeSettings;	// x = intensity
		Math::Vector4 volumeBoxMin;		// the volume's box, full strength inside and fading over a probe spacing outside
		Math::Vector4 volumeBoxMax;

		Math::Matrix sunCascadeMatrices[4];
		Math::Vector4 sunCascadeSpheres[4];	// xyz = center, w = radius
		Math::Vector4 sunCascadeTexels;		// world size of a shadow texel per cascade
		Math::Vector4 sunShadowSettings;	// x = shadow distance, y = 1 if there is a sun shadow, z = slice every cascade reads (-1 = its own)

		uint32_t renderMode;
		float unused1;
		float unused2;
		float unused3;
	};


	Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pPixelConstantBufferData;
	PixelConstantBuffer m_pixelConstantBuffer;


	std::vector<const Light*> m_lightsToRender;
	CaptureMode m_captureMode = CaptureMode::Off;
	bool m_isolated = false;

};

