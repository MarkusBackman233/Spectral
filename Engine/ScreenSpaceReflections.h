#pragma once
#include "PostProcessing.h"
#include <d3d11.h>
#include <wrl.h>
#include "Matrix.h"
#include "Vector4.h"
#include "Vector2.h"

class DeferredPipeline;

// Reflections traced through the depth buffer, colored from the previous frame's lit image.
// SSR_PS traces one jittered ray per pixel, SSRResolve_PS averages that over neighbours and frames.
// PBR_PS reads the resolved result (t10), premultiplied: rgb = color * confidence, a = confidence
class ScreenSpaceReflections :
	public PostProcessing
{
public:
	ScreenSpaceReflections();

	void CreateResources(ID3D11Device* device);
	// The buffers have the viewport size, recreate them when the viewport is resized
	void CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize);
	void ReleaseResources();

	// Before the lighting pass. Returns the resolved reflections, or nullptr when they are off (PBR then reads zero)
	ID3D11ShaderResourceView* Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const DeferredPipeline& deferredPipeline);
	// After the lighting pass, keeps the lit image and the camera for next frame's rays
	void EndFrame(ID3D11DeviceContext* context, const DeviceResources& deviceResources);

private:
	struct PixelConstantBuffer
	{
		Math::Matrix viewProjection;
		Math::Matrix viewProjectionInverse;
		Math::Matrix currentToPreviousClip;
		Math::Vector4 cameraPosition;
		Math::Vector4 settings;
		Math::Vector4 depthParameters;
		Math::Vector4 frameData;
	} m_pixelConstantBuffer;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_pPixelConstantBufferData;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> m_resolveShader;

	struct Target
	{
		Microsoft::WRL::ComPtr<ID3D11Texture2D> Texture;
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> RTV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> SRV;
	};
	void CreateTarget(ID3D11Device* device, const Math::Vector2& size, Target& target);

	Math::Vector2 m_size;
	Target m_trace;
	Target m_resolved[2];	// ping-pong, one is written while last frame's is read
	int m_currentResolved = 0;
	bool m_resolvedHistoryValid = false;

	Microsoft::WRL::ComPtr<ID3D11Texture2D>          m_litHistoryTexture;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_litHistorySRV;
	bool m_litHistoryValid = false;

	// Last frame's camera. Rotation and position are kept apart so reprojection works with small, camera relative numbers
	Math::Matrix m_previousViewRotation;
	Math::Matrix m_previousProjection;
	Math::Vector3 m_previousCameraPosition;
	uint32_t m_frameIndex = 0;
};
