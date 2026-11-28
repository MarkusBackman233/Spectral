#pragma once

#include <d3d11.h>
#include <wrl.h>
#include "matrix.h"
#include "Vector2.h"

class Mesh;
class ShadowManager;
class InstanceManager;
class DeviceResources;

class DeferredPipeline
{
public:


	DeferredPipeline();

	void CreateResources(ID3D11Device* device, const Math::Vector2& windowSize);
	void ReleaseResources();

	// Batches and single instances outside the camera's side planes are always skipped. frustumCull marks a probe
	// capture (no grass)
	void RenderGBuffer(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const InstanceManager& instanceManager, const ShadowManager& shadowmanager, Math::Vector2 viewportSize, bool frustumCull = false);
	
	// Transparent and additive surfaces, back to front, blended over the lit scene. Runs inside PbrRender::Process with
	// the forward lighting bound and the scene's depth buffer (tested, not written)
	void RenderTransparent(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const InstanceManager& instanceManager);

	ID3D11ShaderResourceView* GetSRV() const;

private:
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_gBufferTexture;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_gBufferRTV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_gBufferSRV;

	Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pVertexConstantBufferData;
	Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_transparentDepthState;
	Microsoft::WRL::ComPtr<ID3D11BlendState>        m_premultipliedBlendState;
	Microsoft::WRL::ComPtr<ID3D11BlendState>        m_additiveBlendState;
	// The lit opaque scene, copied before the transparent surfaces draw so project shaders can read what is behind
	// them (refraction, Spectral.hlsli SceneBehindColor). Register t51, see Lighting.hlsli
	Microsoft::WRL::ComPtr<ID3D11Texture2D>          m_sceneColorTexture;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_sceneColorSRV;

	struct VertexConstantBuffer
	{
		Math::Matrix viewProjection;
		Math::Vector4 cameraPos;
	};

	static_assert((sizeof(VertexConstantBuffer) % 16) == 0, "Constant Buffer size must be 16-byte aligned");

	VertexConstantBuffer m_vertexConstantBuffer;

};

