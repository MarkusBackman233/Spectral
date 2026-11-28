#pragma once
#include "PostProcessing.h"
#include <array>
#include <algorithm>
#include <vector>
#include <d3d11.h>
#include <wrl.h>
#include "Vector3.h"
#include "Vector4.h"

// What a ReflectionProbeComponent hands to the renderer every frame. Like Source 2's env_cubemap_box and env_cubemap:
// a box or a sphere of influence, optionally used for parallax correction, and a priority for where they overlap
struct ReflectionProbe
{
	enum class Shape : uint8_t
	{
		Box,
		Sphere,
	};
	Math::Vector3 Position;			// capture point
	Shape InfluenceShape = Shape::Box;
	Math::Vector3 BoxOffset;		// center of the box or sphere relative to the capture point, rooms are rarely centered on it
	Math::Vector3 Extents;			// half size of the box the probe lights
	float Radius = 5.0f;			// of the sphere
	float BlendDistance = 0.2f;		// full strength inside the shape, fading out over this distance outside it
	float Intensity = 1.0f;
	// Reflections are looked up where the reflected ray leaves the shape (parallax correction), which fits a room
	// whose walls are the shape. Off for open areas: the capture is used like a sky, from infinitely far away
	bool Parallax = true;
	// Where probes overlap the higher priority wins, then the smaller one
	int Priority = 0;
	bool AutoPlaced = false;		// made by ReflectionProbePlacement, placing again replaces it
	bool BakeRequested = false;		// set by the editor's bake button, the manager clears it

	float GetVolume() const;
};

// Bakes reflection probes and keeps their maps for PBR_PS.
// A capture renders the lit scene in all six directions from the probe (RenderManager::CaptureReflectionProbe),
// then it is filtered into an irradiance map (diffuse light, the "global illumination" of a room) and prefiltered
// specular mips (reflections). One probe is captured per frame. The first capture of a probe sees direct light only,
// so interiors don't pick up sky light that can't reach them, the second one adds the light bounced off the first
class ReflectionProbeManager :
	public PostProcessing
{
public:
	// Many small probes, like a Source 2 map: every room and corridor gets its own. Also the size of PBR_PS's arrays
	static constexpr int MaxProbes = 64;
	static constexpr unsigned int CaptureSize = 128;
	static constexpr unsigned int IrradianceSize = 32;
	static constexpr unsigned int SpecularMips = 8;	// 128 down to 1, PBR_PS samples roughness * 7
	static constexpr int Bounces = 2;

	void CreateResources(ID3D11Device* device);

	// Called by probe components while the scene is drawn
	void SubmitProbe(ReflectionProbe* probe);
	// Every probe is captured again, e.g. after lights were moved
	void RequestBakeAll() { m_bakeAllRequested = true; }
	// A probe of the last frame still has bounces to capture (or a bake was requested and not started)
	bool IsBaking() const
	{
		return m_bakeAllRequested || std::any_of(m_slots.begin(), m_slots.end(), [](const Slot& slot) { return slot.Probe && slot.NextBounce < Bounces; });
	}

	struct CaptureJob
	{
		const ReflectionProbe* Probe = nullptr;
		int Slot = -1;
		int Bounce = 0;		// 0 = direct light only, 1 = plus the light of the probes baked before
	};
	// Assigns slots to this frame's probes and picks the probe to capture, nullptr Probe if there is nothing to do
	// or capturing isn't allowed yet (the GI volume is baking)
	CaptureJob Update(bool allowCapture = true);
	// The face (0..5, D3D cube order) is in the top left CaptureSize square of the lit image
	void CopyCaptureFace(ID3D11DeviceContext* context, ID3D11RenderTargetView* litImage, int face);
	// Filters the captured faces into the job's slot
	void FinishCapture(ID3D11DeviceContext* context, const CaptureJob& job);

	struct ShaderProbe
	{
		Math::Vector4 Center;	// xyz = box or sphere center
		Math::Vector4 Extents;	// xyz = half size (sphere: x = radius), w = 1 for a sphere
		Math::Vector4 CaptureOffset;	// xyz = capture point - center, reflections are looked up from the capture point, w = 1 for parallax
		Math::Vector4 Data;		// x = slot, y = intensity, z = blend distance
	};
	// Baked probes of this frame, highest priority first, then the smallest so a small room wins over the big
	// volume around it
	int GetShaderProbes(ShaderProbe* probes, int maxCount) const;

	ID3D11ShaderResourceView* GetIrradianceSRV() const { return m_irradianceSRV.Get(); }
	ID3D11ShaderResourceView* GetSpecularSRV() const { return m_specularSRV.Get(); }

private:
	struct Slot
	{
		const ReflectionProbe* Probe = nullptr;
		Math::Vector3 BakedPosition;
		Math::Vector3 LastPosition;
		int StableFrames = 0;	// a probe being dragged around is baked once it stops
		int NextBounce = 0;		// Bounces = done
		bool Baked = false;
	};
	std::array<Slot, MaxProbes> m_slots;
	std::vector<ReflectionProbe*> m_submitted;
	std::vector<const ReflectionProbe*> m_frameProbes;	// last Update's probes, read while lighting
	bool m_bakeAllRequested = false;

	struct FilterConstantBuffer
	{
		Math::Vector4 Settings; // x = face, y = 0 irradiance / 1 specular, z = roughness, w = capture resolution
	};
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_filterConstantBuffer;

	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_captureTexture;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_captureSRV;

	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_irradianceSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_specularSRV;
	// [slot * 6 + face] and [(slot * 6 + face) * SpecularMips + mip]
	std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>> m_irradianceRTVs;
	std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>> m_specularRTVs;
};
