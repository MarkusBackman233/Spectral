#pragma once
#include "PostProcessing.h"
#include <d3d11.h>
#include <wrl.h>
#include "Vector2.h"
#include "Vector4.h"

// HDR lit image to display colors (Tonemap_PS): bloom, exposure, AgX, the scene's look.
// Writes an 8 bit image with luma in alpha that FXAA reads
class Tonemapper :
	public PostProcessing
{
public:
	void CreateResources(ID3D11Device* device);
	void CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize);
	void ReleaseResources();

	// otherView: a second view drawn in the same frame (the prefab editor), it leaves the scene's auto exposure alone
	void Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, ID3D11ShaderResourceView* bloom, int bloomMipCount, bool otherView = false);
	ID3D11ShaderResourceView* GetSRV() const { return m_SRV.Get(); }

private:
	// Histogram of the HDR image and the adapted exposure, both stay on the GPU (AutoExposure*_CS)
	void UpdateAutoExposure(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const struct AutoExposureSettings& settings);

	struct TonemapConstantBuffer
	{
		Math::Vector4 Settings;	// x = exposure multiplier, y = bloom intensity, z = 1 / bloom mip count, w = 0 AgX / 1 legacy
		Math::Vector4 LookOffset;	// w = saturation
		Math::Vector4 LookSlope;
		Math::Vector4 LookPower;
		Math::Vector4 ExposureSettings;	// x = 1 auto exposure on
	};
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_constantBuffer;

	struct AutoExposureConstantBuffer
	{
		Math::Vector4 HistogramRange;	// x = min log2 luminance, y = 1 / (max - min), zw = image size
		Math::Vector4 ExposureLimits;	// x = min EV, y = max EV, z = compensation EV
		Math::Vector4 Adaptation;		// x = delta time, y = bright speed, z = dark speed, w = 1 snap to the target
	};
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_autoExposureConstantBuffer;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_histogramShader;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_adaptShader;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_histogramUAV;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_exposureUAV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_exposureSRV;
	// Off last frame, the next metering jumps straight to its target instead of fading from an old exposure
	bool m_autoExposureWasEnabled = false;

	Math::Vector2 m_size;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_RTV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_SRV;
};
