#include "Tonemapper.h"
#include "iRender.h"
#include "SceneManager.h"
#include "Scene.h"
#include "ProfilerManager.h"
#include "DeviceResources.h"
#include "Camera.h"
#include "TimeManager.h"
#include "IOManager.h"
#ifdef EDITOR
#include "Editor.h"
#endif
#include <cmath>

namespace
{
    // Must match BIN_COUNT in AutoExposureHistogram_CS / AutoExposureAdapt_CS
    constexpr UINT HistogramBins = 128;
    // log2 luminance the histogram covers, about starlight to the sun's disc
    constexpr float HistogramMinLog = -14.0f;
    constexpr float HistogramMaxLog = 10.0f;

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> LoadComputeShader(ID3D11Device* device, const char* name)
    {
        const std::vector<char> bytecode = Render::LoadShaderBytecode((IOManager::ExecutableDirectory / "shaders" / name).string());
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
        ThrowIfFailed(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, shader.GetAddressOf()));
        return shader;
    }

    Microsoft::WRL::ComPtr<ID3D11Buffer> CreateStructuredBuffer(ID3D11Device* device, UINT stride, UINT count, UINT bindFlags)
    {
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.ByteWidth = stride * count;
        desc.BindFlags = bindFlags;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        // Zeros: an empty histogram and an exposure of 0 EV
        const std::vector<char> zeros(desc.ByteWidth, 0);
        D3D11_SUBRESOURCE_DATA data{ zeros.data(), 0, 0 };
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        ThrowIfFailed(device->CreateBuffer(&desc, &data, buffer.GetAddressOf()));
        return buffer;
    }
}

void Tonemapper::CreateResources(ID3D11Device* device)
{
    ThrowIfFailed(Render::CreatePixelShader(device, "Tonemap_PS.cso", &m_pixelShader));
    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(TonemapConstantBuffer), m_constantBuffer));

    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(AutoExposureConstantBuffer), m_autoExposureConstantBuffer));
    m_histogramShader = LoadComputeShader(device, "AutoExposureHistogram_CS.cso");
    m_adaptShader = LoadComputeShader(device, "AutoExposureAdapt_CS.cso");
    const auto histogram = CreateStructuredBuffer(device, sizeof(UINT), HistogramBins, D3D11_BIND_UNORDERED_ACCESS);
    ThrowIfFailed(device->CreateUnorderedAccessView(histogram.Get(), nullptr, m_histogramUAV.GetAddressOf()));
    const auto exposure = CreateStructuredBuffer(device, sizeof(float), 1, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
    ThrowIfFailed(device->CreateUnorderedAccessView(exposure.Get(), nullptr, m_exposureUAV.GetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(exposure.Get(), nullptr, m_exposureSRV.GetAddressOf()));
    PostProcessing::CreatePostProcessingResources(device);
}

void Tonemapper::CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize)
{
    m_size = viewportSize;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(viewportSize.x);
    desc.Height = static_cast<UINT>(viewportSize.y);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
    ThrowIfFailed(device->CreateRenderTargetView(texture.Get(), nullptr, m_RTV.GetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), nullptr, m_SRV.GetAddressOf()));
}

void Tonemapper::ReleaseResources()
{
    m_RTV.Reset();
    m_SRV.Reset();
}

void Tonemapper::Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, ID3D11ShaderResourceView* bloom, int bloomMipCount, bool otherView)
{
    ProfileFunction
    const auto& settings = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();

    D3D11_VIEWPORT viewport{ 0.0f, 0.0f, m_size.x, m_size.y, 0.0f, 1.0f };
    context->RSSetViewports(1, &viewport);
    ID3D11RenderTargetView* renderTarget = m_RTV.Get();
    context->OMSetRenderTargets(1, &renderTarget, nullptr);

    // After the HDR target is unbound as a render target, so the compute shader can read it
    const AutoExposureSettings& autoExposure = Render::GetCamera()->AutoExposure;
    const bool useAutoExposure = autoExposure.Enabled && !otherView;
    if (useAutoExposure)
    {
        UpdateAutoExposure(context, deviceResources, autoExposure);
    }
    if (!otherView)
    {
        m_autoExposureWasEnabled = autoExposure.Enabled;
    }

    SetVertexBuffer(context);
    Render::SetShaders(m_pixelShader, m_vertexShader, m_inputLayout, context);

    // The editor camera has no auto exposure, a dark scene the game camera brightens by itself looks black while
    // editing. The editor exposure brightens the editor's views (also the prefab editor) until the game plays
    float exposureEV = settings.ExposureEV;
#ifdef EDITOR
    if (!Editor::GetInstance()->IsStarted())
    {
        exposureEV += settings.EditorExposureEV;
    }
#endif

    TonemapConstantBuffer constants;
    constants.Settings = Math::Vector4(
        std::pow(2.0f, exposureEV),
        bloom ? std::max(settings.BloomIntensity, 0.0f) : 0.0f,
        bloomMipCount > 0 ? 1.0f / static_cast<float>(bloomMipCount) : 0.0f,
        static_cast<float>(settings.Tonemapper));
    constants.LookOffset = Math::Vector4(settings.LookOffset.x, settings.LookOffset.y, settings.LookOffset.z, settings.LookSaturation);
    constants.LookSlope = settings.LookSlope;
    constants.LookPower = settings.LookPower;
    constants.ExposureSettings = Math::Vector4(useAutoExposure ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 0, m_constantBuffer, &constants, context);

    ID3D11ShaderResourceView* resources[3] = { deviceResources.RenderTargetSRV(), bloom, m_exposureSRV.Get() };
    context->PSSetShaderResources(0, 3, resources);
    context->Draw(4, 0);
    ID3D11ShaderResourceView* nullSRVs[3] = { nullptr, nullptr, nullptr };
    context->PSSetShaderResources(0, 3, nullSRVs);
    ID3D11RenderTargetView* nullRTV = nullptr;
    context->OMSetRenderTargets(1, &nullRTV, nullptr);
}

void Tonemapper::UpdateAutoExposure(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const AutoExposureSettings& settings)
{
    ProfileFunction
    AutoExposureConstantBuffer constants;
    constants.HistogramRange = Math::Vector4(HistogramMinLog, 1.0f / (HistogramMaxLog - HistogramMinLog), m_size.x, m_size.y);
    constants.ExposureLimits = Math::Vector4(settings.MinEV, std::max(settings.MaxEV, settings.MinEV), settings.CompensationEV, 0.0f);
    constants.Adaptation = Math::Vector4(TimeManager::GetDeltaTime(), std::max(settings.BrightAdaptSpeed, 0.0f),
        std::max(settings.DarkAdaptSpeed, 0.0f), m_autoExposureWasEnabled ? 0.0f : 1.0f);
    context->UpdateSubresource(m_autoExposureConstantBuffer.Get(), 0, nullptr, &constants, 0, 0);
    context->CSSetConstantBuffers(0, 1, m_autoExposureConstantBuffer.GetAddressOf());

    ID3D11UnorderedAccessView* uavs[2] = { m_histogramUAV.Get(), m_exposureUAV.Get() };
    context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    ID3D11ShaderResourceView* hdr = deviceResources.RenderTargetSRV();
    context->CSSetShaderResources(0, 1, &hdr);

    context->CSSetShader(m_histogramShader.Get(), nullptr, 0);
    context->Dispatch((static_cast<UINT>(m_size.x) + 15) / 16, (static_cast<UINT>(m_size.y) + 15) / 16, 1);
    context->CSSetShader(m_adaptShader.Get(), nullptr, 0);
    context->Dispatch(1, 1, 1);

    ID3D11UnorderedAccessView* nullUAVs[2] = { nullptr, nullptr };
    context->CSSetUnorderedAccessViews(0, 2, nullUAVs, nullptr);
    ID3D11ShaderResourceView* nullSRV = nullptr;
    context->CSSetShaderResources(0, 1, &nullSRV);
    context->CSSetShader(nullptr, nullptr, 0);
}
