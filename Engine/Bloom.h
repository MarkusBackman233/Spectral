#pragma once
#include "PostProcessing.h"
#include <vector>
#include <d3d11.h>
#include <wrl.h>
#include "Vector2.h"
#include "Vector4.h"

// Glow around bright parts of the HDR image, a chain of half size mips blurred down and back up (Bloom_PS).
// Tonemapper adds the result on top of the image
class Bloom :
	public PostProcessing
{
public:
	void CreateResources(ID3D11Device* device);
	// The mips depend on the viewport size
	void CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize);
	void ReleaseResources();

	// Returns the blurred bright parts (half resolution), nullptr when bloom is off
	ID3D11ShaderResourceView* Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources);
	int GetMipCount() const { return static_cast<int>(m_mips.size()); }

private:
	static constexpr int MaxMips = 6;

	struct Mip
	{
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> RTV;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> SRV;
		Math::Vector2 Size;
	};
	std::vector<Mip> m_mips;
	Math::Vector2 m_viewportSize;

	struct BloomConstantBuffer
	{
		Math::Vector4 Settings;	// x = 0 first downsample / 1 downsample / 2 upsample, y = threshold, z = soft knee, w = upsample radius
		Math::Vector4 TexelSize;
	};
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_constantBuffer;
	Microsoft::WRL::ComPtr<ID3D11BlendState> m_additiveBlendState;
};
