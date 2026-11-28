#pragma once
#include "ParticleRenderer.h"
#include <cstdint>
#include <memory>
#include <vector>
#include <array>
#include <d3d11.h>
#include <wrl/client.h>
#include "Matrix.h"
#include "OrthographicCamera.h"
#include "InstanceManager.h"

class Mesh;
struct Light;

class ShadowManager
{
public:
	ShadowManager();

	void CreateResources(ID3D11Device* device);

	// Reflection probe captures happen away from the camera. The camera's cascades don't reach
	// there and the lights near the camera have the shadow maps, so sunlight and lamps leaked through walls into bakes.
	// Bounds is what the captures can see, it gets a sun shadow of its own. Focus is where the probes are, the lights
	// closest to it get the point and spot shadows this frame
	struct BakeArea
	{
		Math::Vector3 BoundsMin;
		Math::Vector3 BoundsMax;
		Math::Vector3 FocusMin;
		Math::Vector3 FocusMax;
	};
	// lights are the ones submitted this frame, point and spot lights with CastShadows get a shadow map if there is a free slot
	// localShadows false leaves the point and spot shadow maps as they are, for a second view drawn in the same frame
	// (the prefab editor) that must not take the scene's cached shadow slots
	void DrawShadowDepth(ID3D11DeviceContext* context, const InstanceManager& instanceManager, const std::vector<const Light*>& lights, const BakeArea* bake = nullptr, bool localShadows = true);
	// Sun shadows: cascaded shadow maps, each cascade covers a bounding sphere of a slice of the camera's view
	// and is moved in whole texels only, so its edges don't crawl when the camera moves or turns
	static constexpr int CascadeCount = 4;
	static constexpr uint16_t CascadeResolution = 2048;
	struct Cascade
	{
		Math::Matrix ViewProjection;	// transposed for the shader
		Math::Vector4 Sphere;			// xyz = center, w = radius
		float TexelSize = 0.0f;			// world size of one shadow texel
	};
	const Cascade& GetCascade(int index) const { return m_cascades[index]; }
	bool HasSunShadow() const { return m_hasSunShadow; }
	// The sun shadow over the bake area, in the slice after the cascades. Only drawn on frames given a BakeArea
	static constexpr int BakeCascadeSlice = CascadeCount;
	bool HasBakeShadow() const { return m_hasBakeShadow; }
	const Cascade& GetBakeCascade() const { return m_bakeCascade; }
	ID3D11ShaderResourceView* GetShadowTexture() const { return m_sunShadowResourceView.Get(); }

	ID3D11SamplerState* GetShadowCompareSamplerState() const { return m_comparisonSamplerState.Get(); }

	// The lights closest to the camera get these. A point light keeps its shadow map between frames and only the ones
	// that moved (or just got a map) are redrawn every frame, the others take turns, PointShadowUpdatesPerFrame at a time
	static constexpr int MaxPointShadows = 16;
	static constexpr int MaxSpotShadows = 8;
	static constexpr int PointShadowUpdatesPerFrame = 4;
	// Point and spot lights cast shadows this far at most: past it their light is weak, and a strong lamp's shadow map
	// would hold everything in a 100 m radius. Points beyond are lit like before the map was drawn
	static constexpr float MaxLocalShadowDistance = 40.0f;

	struct LocalShadow
	{
		const Light* SourceLight = nullptr;
		int Slot = -1;					// cube index for point lights, array slice for spot lights
		Math::Matrix ViewProjection;	// spot lights only, transposed for the shader
		float NearClip = 0.0f;
		float FarClip = 0.0f;
		float TexelScale = 0.0f;		// world size of one shadow texel per unit of distance from the light
	};
	// nullptr if the light has no shadow this frame
	const LocalShadow* FindLocalShadow(const Light* light) const;

	ID3D11ShaderResourceView* GetPointShadowTexture() const { return m_pointShadowResourceView.Get(); }
	ID3D11ShaderResourceView* GetSpotShadowTexture() const { return m_spotShadowResourceView.Get(); }



private:
	void SetupCascades();
	using InstanceList = std::vector<std::pair<DrawableInstance, InstanceManager::InstanceData>>;
	void DrawLocalShadows(ID3D11DeviceContext* context, const InstanceList& instances, const std::vector<const Light*>& lights, const BakeArea* bake);
	void DrawBakeShadow(ID3D11DeviceContext* context, const InstanceList& instances, const BakeArea& bake);
	// The frame's terrains while DrawShadowDepth runs
	const std::vector<TerrainComponent*>* m_terrains = nullptr;
	// The pass's instance manager, culls single instances of a batch
	const InstanceManager* m_instanceManager = nullptr;
	// Batches whose bounds are out of the light's reach are skipped. Axis >= 0 also skips the ones on the wrong side
	// of a point light cube face (Axis 0/1/2 = x/y/z, Sign = +1 or -1)
	struct ShadowCull
	{
		Math::Vector3 Center;
		float Radius = FLT_MAX;
		int Axis = -1;
		float Sign = 1.0f;
	};
	// coveredBy: a sun cascade's batches whose box and shadow (swept along the sun) stay inside the previous cascade's
	// sharp part are skipped, the view never reads them from this cascade
	// impostors: trees cast the shadow of their impostor (far cascades, point and spot lights)
	// farProxies: the coarsest geometry LOD (the second cascade)
	// Opaque particle systems (alpha cut) into the current depth target, see ParticleRenderer
	void DrawParticleShadows(ID3D11DeviceContext* context, const Math::Matrix& viewProjection);
	std::vector<ParticleRenderer::Batch*> m_opaqueParticles;
	void DrawInstances(ID3D11DeviceContext* context, const InstanceList& instances, const Math::Matrix& viewProjection, const ShadowCull& cull = ShadowCull{}, const Math::Vector4* coveredBy = nullptr, bool impostors = false, bool farProxies = false);

	struct PointShadowSlot
	{
		const Light* SourceLight = nullptr;
		// What the map was drawn with, a light that moved is redrawn right away
		Math::Vector3 Position;
		float FarClip = 0.0f;
		uint64_t LastUpdate = 0;	// 0 = never drawn for this light
	};
	std::array<PointShadowSlot, MaxPointShadows> m_pointSlots;
	uint64_t m_frame = 0;
	void CreateShadowArray(ID3D11Device* device, uint16_t size, uint32_t slices, bool cube,
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& resourceView, std::vector<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>>& sliceViews);

	std::vector<LocalShadow> m_localShadows;
	static constexpr uint16_t PointShadowMapSize = 512;
	static constexpr uint16_t SpotShadowMapSize = 1024;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_pointShadowResourceView;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_spotShadowResourceView;
	std::vector<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>> m_pointShadowSliceViews;
	std::vector<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>> m_spotShadowSliceViews;
	Microsoft::WRL::ComPtr<ID3D11RasterizerState>    m_localShadowRasterizer;

	std::array<Cascade, CascadeCount> m_cascades;
	bool m_hasSunShadow = false;
	// The far cascades (FirstAlternatingCascade and up) are redrawn every other frame, taking turns: their texels are
	// tens of centimeters wide and a frame late is not visible there. A kept cascade keeps its matrix and sphere, so the
	// view reads it where it was drawn. Valid only while the main view drew it (a second view, RenderView, draws the
	// cascades for its own camera into the same slices) and the sun and the cascade's size stay the same
	static constexpr int FirstAlternatingCascade = 2;
	std::array<bool, CascadeCount> m_cascadeKept{};
	Math::Vector3 m_cascadeSun;
	uint32_t m_cascadeFrame = 0;
	Cascade m_bakeCascade;
	bool m_hasBakeShadow = false;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_sunShadowResourceView;
	std::vector<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>> m_sunShadowSliceViews;
	Microsoft::WRL::ComPtr<ID3D11InputLayout>        m_pInputLayout;
	Microsoft::WRL::ComPtr<ID3D11VertexShader>       m_pVertexShader;
	Microsoft::WRL::ComPtr<ID3D11PixelShader>        m_pPixelShader;
	Microsoft::WRL::ComPtr<ID3D11Buffer>             m_pVertexConstantBufferData;
	Microsoft::WRL::ComPtr<ID3D11SamplerState>		 m_comparisonSamplerState;
	Microsoft::WRL::ComPtr<ID3D11RasterizerState>    m_shadowRasterizer;
	// Materials with dithered alpha draw their shadow depth with ShadowDither_PS
	Microsoft::WRL::ComPtr<ID3D11PixelShader>        m_pDitherPixelShader;
	Microsoft::WRL::ComPtr<ID3D11Buffer>             m_pDitherConstantBufferData;
	Microsoft::WRL::ComPtr<ID3D11SamplerState>       m_ditherSamplerState;

};

