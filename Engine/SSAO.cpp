#include "SSAO.h"
#include "iRender.h"
#include "SceneManager.h"
#include "Scene.h"
#include "DeferredPipeline.h"
#include <random>
#include "ProfilerManager.h"
#include "DeviceResources.h"

SSAO::SSAO()
    : PostProcessing()
{

}

void SSAO::CreateResources(ID3D11Device* device)
{
    ThrowIfFailed(Render::CreatePixelShader(device, "SSAO_PS.cso", &m_pixelShader));
    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(PixelConstantBuffer), m_pPixelConstantBufferData));
    PostProcessing::CreatePostProcessingResources(device);

    // Hemisphere kernel around +z with lengths spread evenly from 0.2 to 1 of the radius. The usual kernel that also
    // multiplies by a random length put most samples within a fifth of the radius, so corners only got a thin dark line
    std::uniform_real_distribution<float> randomFloats(0.0f, 1.0f);
    std::default_random_engine generator;

    auto Lerp = [&](float a, float b, float f) {return a + f * (b - a); };

    for (int i = 0; i < SampleCount; ++i)
    {
        // z of at least 0.15 keeps samples off the surface plane, grazing samples hit neighbouring pixels of flat ground
        Math::Vector3 sample(randomFloats(generator) * 2.0f - 1.0f,
            randomFloats(generator) * 2.0f - 1.0f,
            Lerp(0.15f, 1.0f, randomFloats(generator)));

        sample = sample.GetNormal();
        sample *= Lerp(0.2f, 1.0f, (static_cast<float>(i) + 0.5f) / static_cast<float>(SampleCount));

        m_pixelConstantBuffer.kernelPosition[i] = Math::Vector4(sample, 1.0f);
    }
}

void SSAO::CreateTargets(ID3D11Device* device, const Math::Vector2& viewportSize)
{
    m_size = viewportSize;

    D3D11_TEXTURE2D_DESC textureDesc = {};
    textureDesc.Width = static_cast<UINT>(viewportSize.x);
    textureDesc.Height = static_cast<UINT>(viewportSize.y);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    textureDesc.CPUAccessFlags = 0;
    textureDesc.MiscFlags = 0;
    textureDesc.Format = DXGI_FORMAT_R8_UNORM;

    ThrowIfFailed(device->CreateTexture2D(&textureDesc, nullptr, m_SSAOTexture.GetAddressOf()));
    ThrowIfFailed(device->CreateRenderTargetView(m_SSAOTexture.Get(), nullptr, m_SSAORTV.GetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(m_SSAOTexture.Get(), nullptr, m_SSAOSRV.GetAddressOf()));
}

void SSAO::Process(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const DeferredPipeline& deferredPipeline)
{
    ProfileFunction
    ID3D11RenderTargetView* renderTargets[] = { m_SSAORTV.Get() };
    context->OMSetRenderTargets(1, renderTargets, nullptr);
    SetVertexBuffer(context);
    Render::SetShaders(m_pixelShader, m_vertexShader, m_inputLayout, context);

    ID3D11ShaderResourceView* resources[2] = {
        deferredPipeline.GetSRV(),
        deviceResources.GetDepthSRV(),
    };
    context->PSSetShaderResources(0, 2, resources);

    const Math::Matrix& projection = Render::GetProjectionMatrix();
    m_pixelConstantBuffer.viewProjection = Render::GetViewProjectionMatrix();
    m_pixelConstantBuffer.viewProjectionInverse = (Render::GetViewMatrix() * projection).GetInverse();

    const auto& lightingSettings = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
    m_pixelConstantBuffer.settings.x = lightingSettings.SSAOBias;
    m_pixelConstantBuffer.settings.y = lightingSettings.SSAOIntensity;
    m_pixelConstantBuffer.settings.z = lightingSettings.SSAORadius;
    m_pixelConstantBuffer.settings.w = 0.0f;
    m_pixelConstantBuffer.depthParameters = Math::Vector4(projection.data[2][2], projection.data[3][2], m_size.x, m_size.y);

    Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 0, m_pPixelConstantBufferData, &m_pixelConstantBuffer, context);

    context->Draw(4, 0);

    ID3D11ShaderResourceView* nullSRV[2] = { nullptr, nullptr };
    context->PSSetShaderResources(0, 2, nullSRV);
    ID3D11RenderTargetView* nullRTV = nullptr;
    context->OMSetRenderTargets(1, &nullRTV, nullptr);
}

ID3D11ShaderResourceView* SSAO::GetSRV() const
{
    return m_SSAOSRV.Get();
}

void SSAO::ReleaseResources()
{
    // ComPtrs release themselves, calling Release() on them as well freed the textures twice
    m_SSAOTexture.Reset();
    m_SSAORTV.Reset();
    m_SSAOSRV.Reset();
}
