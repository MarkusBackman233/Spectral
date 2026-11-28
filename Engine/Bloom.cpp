#include "Bloom.h"
#include "iRender.h"
#include "SceneManager.h"
#include "Scene.h"
#include "ProfilerManager.h"
#include "DeviceResources.h"

void Bloom::CreateResources(ID3D11Device* device)
{
    ThrowIfFailed(Render::CreatePixelShader(device, "Bloom_PS.cso", &m_pixelShader));
    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(BloomConstantBuffer), m_constantBuffer));
    PostProcessing::CreatePostProcessingResources(device);

    // Upsampling adds onto the larger mip that already holds its own downsample
    D3D11_BLEND_DESC blendDesc{};
    blendDesc.RenderTarget[0].BlendEnable = TRUE;
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ThrowIfFailed(device->CreateBlendState(&blendDesc, m_additiveBlendState.GetAddressOf()));
}

void Bloom::CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize)
{
    m_viewportSize = viewportSize;
    m_mips.clear();
    unsigned int width = static_cast<unsigned int>(viewportSize.x);
    unsigned int height = static_cast<unsigned int>(viewportSize.y);
    for (int i = 0; i < MaxMips; i++)
    {
        width /= 2;
        height /= 2;
        // Smaller than this only smears a few pixels over the whole screen
        if (width < 8 || height < 8)
        {
            break;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));

        Mip mip;
        ThrowIfFailed(device->CreateRenderTargetView(texture.Get(), nullptr, mip.RTV.GetAddressOf()));
        ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), nullptr, mip.SRV.GetAddressOf()));
        mip.Size = Math::Vector2(static_cast<float>(width), static_cast<float>(height));
        m_mips.push_back(mip);
    }
}

void Bloom::ReleaseResources()
{
    m_mips.clear();
}

ID3D11ShaderResourceView* Bloom::Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources)
{
    ProfileFunction
    const auto& settings = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
    if (settings.BloomIntensity <= 0.0f || m_mips.empty())
    {
        return nullptr;
    }

    SetVertexBuffer(context);
    Render::SetShaders(m_pixelShader, m_vertexShader, m_inputLayout, context);
    ID3D11ShaderResourceView* nullSRV = nullptr;

    const auto pass = [&](ID3D11ShaderResourceView* source, const Math::Vector2& sourceSize, const Mip& target, float mode)
    {
        D3D11_VIEWPORT viewport{ 0.0f, 0.0f, target.Size.x, target.Size.y, 0.0f, 1.0f };
        context->RSSetViewports(1, &viewport);
        ID3D11RenderTargetView* renderTarget = target.RTV.Get();
        context->OMSetRenderTargets(1, &renderTarget, nullptr);
        BloomConstantBuffer constants{
            Math::Vector4(mode, std::max(settings.BloomThreshold, 0.0f), 0.5f, 1.0f),
            Math::Vector4(1.0f / sourceSize.x, 1.0f / sourceSize.y, 0.0f, 0.0f) };
        Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 0, m_constantBuffer, &constants, context);
        context->PSSetShaderResources(0, 1, &source);
        context->Draw(4, 0);
        context->PSSetShaderResources(0, 1, &nullSRV);
    };

    // Down the chain, starting from the lit image
    context->OMSetBlendState(deviceResources.GetDefaultBlendState(), nullptr, 0xffffffff);
    pass(deviceResources.RenderTargetSRV(), m_viewportSize, m_mips[0], 0.0f);
    for (size_t i = 1; i < m_mips.size(); i++)
    {
        pass(m_mips[i - 1].SRV.Get(), m_mips[i - 1].Size, m_mips[i], 1.0f);
    }

    // Back up, each mip gets the blurred smaller one added. mips[0] ends up with every level
    context->OMSetBlendState(m_additiveBlendState.Get(), nullptr, 0xffffffff);
    for (size_t i = m_mips.size() - 1; i > 0; i--)
    {
        pass(m_mips[i].SRV.Get(), m_mips[i].Size, m_mips[i - 1], 2.0f);
    }
    context->OMSetBlendState(deviceResources.GetDefaultBlendState(), nullptr, 0xffffffff);

    ID3D11RenderTargetView* nullRTV = nullptr;
    context->OMSetRenderTargets(1, &nullRTV, nullptr);
    return m_mips[0].SRV.Get();
}
