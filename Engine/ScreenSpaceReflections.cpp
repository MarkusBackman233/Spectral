#include "ScreenSpaceReflections.h"
#include "iRender.h"
#include "SceneManager.h"
#include "Scene.h"
#include "DeferredPipeline.h"
#include "ProfilerManager.h"
#include "DeviceResources.h"
#include "Logger.h"

ScreenSpaceReflections::ScreenSpaceReflections()
    : PostProcessing()
{
}

namespace
{
    // The view matrix without the camera position, it then works on positions relative to the camera
    Math::Matrix GetViewRotation()
    {
        Math::Matrix view = Render::GetViewMatrix();
        view.data[3][0] = 0.0f;
        view.data[3][1] = 0.0f;
        view.data[3][2] = 0.0f;
        return view;
    }
}

void ScreenSpaceReflections::CreateResources(ID3D11Device* device)
{
    ThrowIfFailed(Render::CreatePixelShader(device, "SSR_PS.cso", &m_pixelShader));
    ThrowIfFailed(Render::CreatePixelShader(device, "SSRResolve_PS.cso", &m_resolveShader));
    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(PixelConstantBuffer), m_pPixelConstantBufferData));
    PostProcessing::CreatePostProcessingResources(device);
}

void ScreenSpaceReflections::CreateTarget(ID3D11Device* device, const Math::Vector2& size, Target& target)
{
    D3D11_TEXTURE2D_DESC textureDesc = {};
    textureDesc.Width = static_cast<UINT>(size.x);
    textureDesc.Height = static_cast<UINT>(size.y);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    // Alpha is the confidence, R11G11B10 like the lit image has none
    textureDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

    ThrowIfFailed(device->CreateTexture2D(&textureDesc, nullptr, target.Texture.GetAddressOf()));
    ThrowIfFailed(device->CreateRenderTargetView(target.Texture.Get(), nullptr, target.RTV.GetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(target.Texture.Get(), nullptr, target.SRV.GetAddressOf()));
}

void ScreenSpaceReflections::CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize)
{
    m_size = viewportSize;
    CreateTarget(device, viewportSize, m_trace);
    CreateTarget(device, viewportSize, m_resolved[0]);
    CreateTarget(device, viewportSize, m_resolved[1]);
    m_resolvedHistoryValid = false;
}

void ScreenSpaceReflections::ReleaseResources()
{
    for (Target* target : { &m_trace, &m_resolved[0], &m_resolved[1] })
    {
        target->Texture.Reset();
        target->RTV.Reset();
        target->SRV.Reset();
    }
    m_resolvedHistoryValid = false;
}

ID3D11ShaderResourceView* ScreenSpaceReflections::Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const DeferredPipeline& deferredPipeline)
{
    ProfileFunction
    const auto& lightingSettings = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
    // The first frame has no lit image to reflect yet
    if (lightingSettings.SSRIntensity <= 0.0f || !m_litHistoryValid || !m_trace.RTV)
    {
        m_resolvedHistoryValid = false;
        return nullptr;
    }

    const Math::Matrix& projection = Render::GetProjectionMatrix();
    m_pixelConstantBuffer.viewProjection = Render::GetViewProjectionMatrix();
    m_pixelConstantBuffer.viewProjectionInverse = (Render::GetViewMatrix() * projection).GetInverse();
    // Screen to camera relative position, shifted by how far the camera moved, to last frame's screen. With a still
    // camera the shift is exactly zero and this is the identity, going through world space was off by a fraction of a pixel
    const Math::Vector3 cameraPosition = Render::GetCameraPosition();
    Math::Matrix currentToPrevious = (GetViewRotation() * projection).GetInverse()
        * Math::Matrix::MakeTranslation(cameraPosition - m_previousCameraPosition)
        * (m_previousViewRotation * m_previousProjection);
    currentToPrevious.Transpose();
    m_pixelConstantBuffer.currentToPreviousClip = currentToPrevious;
    m_pixelConstantBuffer.cameraPosition = Math::Vector4(cameraPosition, 1.0f);
    m_pixelConstantBuffer.settings = Math::Vector4(
        lightingSettings.SSRIntensity,
        std::max(lightingSettings.SSRMaxDistance, 0.1f),
        std::max(lightingSettings.SSRThickness, 0.001f),
        m_resolvedHistoryValid ? 1.0f : 0.0f);
    m_pixelConstantBuffer.depthParameters = Math::Vector4(projection.data[2][2], projection.data[3][2], m_size.x, m_size.y);
    m_pixelConstantBuffer.frameData = Math::Vector4(static_cast<float>(m_frameIndex % 1024), 0.0f, 0.0f, 0.0f);
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 0, m_pPixelConstantBufferData, &m_pixelConstantBuffer, context);

    SetVertexBuffer(context);
    ID3D11ShaderResourceView* nullSRVs[4] = { nullptr, nullptr, nullptr, nullptr };

    // Trace
    {
        ID3D11RenderTargetView* renderTarget = m_trace.RTV.Get();
        context->OMSetRenderTargets(1, &renderTarget, nullptr);
        Render::SetShaders(m_pixelShader, m_vertexShader, m_inputLayout, context);
        ID3D11ShaderResourceView* resources[3] = { deferredPipeline.GetSRV(), deviceResources.GetDepthSRV(), m_litHistorySRV.Get() };
        context->PSSetShaderResources(0, 3, resources);
        context->Draw(4, 0);
        context->PSSetShaderResources(0, 4, nullSRVs);
    }

    // Resolve into this frame's buffer, reading last frame's
    const Target& current = m_resolved[m_currentResolved];
    const Target& previous = m_resolved[1 - m_currentResolved];
    {
        ID3D11RenderTargetView* renderTarget = current.RTV.Get();
        context->OMSetRenderTargets(1, &renderTarget, nullptr);
        Render::SetShaders(m_resolveShader, m_vertexShader, m_inputLayout, context);
        ID3D11ShaderResourceView* resources[4] = { deferredPipeline.GetSRV(), deviceResources.GetDepthSRV(), m_trace.SRV.Get(), previous.SRV.Get() };
        context->PSSetShaderResources(0, 4, resources);
        context->Draw(4, 0);
        context->PSSetShaderResources(0, 4, nullSRVs);
    }
    ID3D11RenderTargetView* nullRTV = nullptr;
    context->OMSetRenderTargets(1, &nullRTV, nullptr);

    m_resolvedHistoryValid = true;
    m_currentResolved = 1 - m_currentResolved;
    return current.SRV.Get();
}

void ScreenSpaceReflections::EndFrame(ID3D11DeviceContext* context, const DeviceResources& deviceResources)
{
    m_previousViewRotation = GetViewRotation();
    m_previousProjection = Render::GetProjectionMatrix();
    m_previousCameraPosition = Render::GetCameraPosition();
    m_frameIndex++;

    Microsoft::WRL::ComPtr<ID3D11Resource> renderResource;
    deviceResources.GetRenderTarget()->GetResource(renderResource.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Texture2D> renderTexture;
    if (FAILED(renderResource.As(&renderTexture)))
    {
        m_litHistoryValid = false;
        return;
    }

    D3D11_TEXTURE2D_DESC renderDesc;
    renderTexture->GetDesc(&renderDesc);

    // The viewport was resized (or this is the first frame), the old copy doesn't match the screen any more
    D3D11_TEXTURE2D_DESC historyDesc{};
    if (m_litHistoryTexture)
    {
        m_litHistoryTexture->GetDesc(&historyDesc);
    }
    if (!m_litHistoryTexture || historyDesc.Width != renderDesc.Width || historyDesc.Height != renderDesc.Height || historyDesc.Format != renderDesc.Format)
    {
        m_litHistorySRV.Reset();
        m_litHistoryTexture.Reset();
        historyDesc = renderDesc;
        historyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ID3D11Device* device = deviceResources.GetDevice();
        if (FAILED(device->CreateTexture2D(&historyDesc, nullptr, m_litHistoryTexture.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(m_litHistoryTexture.Get(), nullptr, m_litHistorySRV.GetAddressOf())))
        {
            Logger::Error("Could not create the screen space reflection history texture ({}x{})", renderDesc.Width, renderDesc.Height);
            m_litHistoryTexture.Reset();
            m_litHistorySRV.Reset();
            m_litHistoryValid = false;
            return;
        }
    }

    context->CopyResource(m_litHistoryTexture.Get(), renderTexture.Get());
    m_litHistoryValid = true;
}
