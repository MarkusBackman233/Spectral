#pragma once
#include "PostProcessing.h"
#include <d3d11.h>
#include <wrl.h>
#include "Matrix.h"
#include "Vector4.h"
#include "Vector2.h"

class DeferredPipeline;

// Ambient occlusion from the depth buffer and G-buffer normals, written to a single channel texture the PBR pass reads (t7)
class SSAO :
	public PostProcessing
{

public:
	SSAO();

	void CreateResources(ID3D11Device* device);
	// The occlusion texture has the viewport size, recreate it when the viewport is resized
	void CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize);
	void Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const DeferredPipeline& deferredPipeline);
	void ReleaseResources();

	ID3D11ShaderResourceView* GetSRV() const;

private:
	static constexpr int SampleCount = 16;

	struct PixelConstantBuffer
	{
		Math::Matrix viewProjection;
		Math::Matrix viewProjectionInverse;
		Math::Vector4 settings;
		Math::Vector4 depthParameters;
		Math::Vector4 kernelPosition[SampleCount];
	} m_pixelConstantBuffer;
	Microsoft::WRL::ComPtr<ID3D11Buffer>            m_pPixelConstantBufferData;

	Math::Vector2 m_size;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_SSAOTexture;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_SSAORTV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_SSAOSRV;
};
