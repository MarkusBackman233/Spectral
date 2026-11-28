#include "PbrRender.h"
#include "iRender.h"
#include "DeferredPipeline.h"
#include "ShadowManager.h"
#include "SkyboxManager.h"
#include "SceneManager.h"
#include "Logger.h"
#include "ReflectionProbeManager.h"
#include "IrradianceVolumeManager.h"
#include "ProfilerManager.h"
#include "DeviceResources.h"
#include "Light.h"
#include "MathFunctions.h"


PbrRender::PbrRender()
{

}

void PbrRender::CreateResources(ID3D11Device* device)
{
    Render::CreatePixelShader(device, "PBR_PS.cso", &m_pixelShader);
    Render::CreateConstantBuffer(device, sizeof(PixelConstantBuffer), m_pPixelConstantBufferData);
    PostProcessing::CreatePostProcessingResources(device);
}

void PbrRender::Process(
    ID3D11DeviceContext* context, 
    const DeviceResources& deviceResources, 
    const DeferredPipeline& deferredPipeline, 
    const SkyboxManager& skyboxManager, 
    const ShadowManager& shadowManager,
    ID3D11ShaderResourceView* ssao,
    ID3D11ShaderResourceView* reflections,
    const ReflectionProbeManager& reflectionProbes,
    const IrradianceVolumeManager& irradianceVolume,
    const std::function<void(ID3D11DeviceContext*)>& drawTransparent
)
{
    ProfileFunction
    Scene& scene = SceneManager::GetInstance()->GetCurrentScene();
    ID3D11RenderTargetView* renderTarget = deviceResources.GetRenderTarget();
    context->OMSetRenderTargets(1, &renderTarget, nullptr);
    SetVertexBuffer(context);
    Render::SetShaders(m_pixelShader, m_vertexShader, m_inputLayout, context);
    const int nbResources = 19;
    ID3D11ShaderResourceView* resources[nbResources] = {
        deferredPipeline.GetSRV(), 
        deviceResources.GetDepthSRV(),
        nullptr,
        shadowManager.GetShadowTexture(),
        skyboxManager.GetIrradianceCubemap(),
        skyboxManager.GetSpecularCubemap(),
        scene.GetSpecularIntegrationResourceView().Get(),
        ssao,
        shadowManager.GetSpotShadowTexture(),
        shadowManager.GetPointShadowTexture(),
        reflections,
        reflectionProbes.GetIrradianceSRV(),
        reflectionProbes.GetSpecularSRV(),
        irradianceVolume.GetIrradianceSRV(),
        irradianceVolume.GetDistanceSRV(),
        irradianceVolume.GetSideSRV(),
        irradianceVolume.GetChunkSRV(),
        irradianceVolume.GetEntrySRV(),
        irradianceVolume.GetCellSRV()
    };
    context->PSSetShaderResources(0, nbResources, resources);

    auto& lightSettings = scene.GetLightingSettings();

    m_pixelConstantBuffer.Projection = Render::GetProjectionMatrix();
    m_pixelConstantBuffer.viewProjection = Render::GetViewProjectionMatrix();
    m_pixelConstantBuffer.viewProjectionInverse = (Render::GetViewMatrix() * Render::GetProjectionMatrix()).GetInverse();
    m_pixelConstantBuffer.ProjectionInverse = Render::GetProjectionMatrix().GetInverse();
    // Captures see the whole bake area from the probe, the camera's cascades only cover the camera's view. Every
    // cascade is the bake shadow then, and it doesn't fade out with the distance to the probe
    const bool bakeShadow = m_captureMode != CaptureMode::Off && shadowManager.HasBakeShadow();
    for (int i = 0; i < ShadowManager::CascadeCount; i++)
    {
        const ShadowManager::Cascade& cascade = bakeShadow ? shadowManager.GetBakeCascade() : shadowManager.GetCascade(i);
        m_pixelConstantBuffer.sunCascadeMatrices[i] = cascade.ViewProjection;
        m_pixelConstantBuffer.sunCascadeSpheres[i] = cascade.Sphere;
        (&m_pixelConstantBuffer.sunCascadeTexels.x)[i] = cascade.TexelSize;
    }
    m_pixelConstantBuffer.sunShadowSettings = Math::Vector4(bakeShadow ? FLT_MAX : lightSettings.ShadowDistance, shadowManager.HasSunShadow() ? 1.0f : 0.0f,
        bakeShadow ? static_cast<float>(ShadowManager::BakeCascadeSlice) : -1.0f, 0.0f);
    m_pixelConstantBuffer.ambientLighting = lightSettings.AmbientLight;
    m_pixelConstantBuffer.fogColor = lightSettings.FogColor;
    m_pixelConstantBuffer.cameraPosition.x = Render::GetCameraPosition().x;
    m_pixelConstantBuffer.cameraPosition.y = Render::GetCameraPosition().y;
    m_pixelConstantBuffer.cameraPosition.z = Render::GetCameraPosition().z;
    m_pixelConstantBuffer.gamma.x = lightSettings.gamma;

    for (size_t i = 0; i < m_lightsToRender.size() && i < 50; i++)
    {
        const Light* light = m_lightsToRender[i];
    
        m_pixelConstantBuffer.lights[i].position = Math::Vector4(light->Position, light->GetRange());
        m_pixelConstantBuffer.lights[i].direction = Math::Vector4(light->Direction, 1.0f);
        m_pixelConstantBuffer.lights[i].color = light->Color.GetNormalizedColor();
        m_pixelConstantBuffer.lights[i].additionalData.x = static_cast<float>(light->Type);
        m_pixelConstantBuffer.lights[i].additionalData.y = light->Attenuation;
        m_pixelConstantBuffer.lights[i].additionalData.z = cosf(Math::ConvertToRadians(light->InnerConeAngle));
        m_pixelConstantBuffer.lights[i].additionalData.w = cosf(Math::ConvertToRadians(light->OuterConeAngle));

        m_pixelConstantBuffer.lights[i].shadowData = Math::Vector4(-1.0f, 0.0f, 0.0f, 0.0f);
        if (const ShadowManager::LocalShadow* shadow = shadowManager.FindLocalShadow(light))
        {
            m_pixelConstantBuffer.lights[i].shadowData = Math::Vector4(static_cast<float>(shadow->Slot), shadow->NearClip, shadow->FarClip, shadow->TexelScale);
            if (light->Type == Light::LightType::Spot)
            {
                m_pixelConstantBuffer.spotShadowMatrices[shadow->Slot] = shadow->ViewProjection;
            }
        }
    }

    m_pixelConstantBuffer.numLights = static_cast<uint32_t>(std::min(m_lightsToRender.size(), 50ull));

    ReflectionProbeManager::ShaderProbe probes[ReflectionProbeManager::MaxProbes];
    const int probeCount = m_isolated ? 0 : reflectionProbes.GetShaderProbes(probes, ReflectionProbeManager::MaxProbes);
    for (int i = 0; i < probeCount; i++)
    {
        m_pixelConstantBuffer.probeCenters[i] = probes[i].Center;
        m_pixelConstantBuffer.probeExtents[i] = probes[i].Extents;
        m_pixelConstantBuffer.probeData[i] = probes[i].Data;
        m_pixelConstantBuffer.probeCaptureOffsets[i] = probes[i].CaptureOffset;
    }
    IrradianceVolumeManager::ShaderData volume = irradianceVolume.GetShaderData();
    if (m_isolated)
    {
        volume.Counts.w = 0.0f; // no baked data
    }
    m_pixelConstantBuffer.volumeOrigin = volume.Origin;
    m_pixelConstantBuffer.volumeCounts = volume.Counts;
    m_pixelConstantBuffer.volumeSettings = volume.Settings;
    m_pixelConstantBuffer.volumeBoxMin = volume.BoxMin;
    m_pixelConstantBuffer.volumeBoxMax = volume.BoxMax;
    m_pixelConstantBuffer.probeSettings = Math::Vector4(
        static_cast<float>(probeCount),
        m_captureMode == CaptureMode::DirectLight ? 1.0f : 0.0f,
        m_captureMode != CaptureMode::Off ? 1.0f : 0.0f,
        0.0f);

    const Math::Matrix& projection = Render::GetProjectionMatrix();
    const Math::Vector2 viewportSize = Render::GetViewportSizef();
    m_pixelConstantBuffer.depthParameters = Math::Vector4(projection.data[2][2], projection.data[3][2], viewportSize.x, viewportSize.y);

    // Probe captures always see the lit scene, with Unlit on while baking the probes were baked unlit
    m_pixelConstantBuffer.renderMode = m_captureMode == CaptureMode::Off ? m_renderMode : RENDER_MODE_DEFAULT;

    Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 0, m_pPixelConstantBufferData, &m_pixelConstantBuffer, context);


    context->Draw(4, 0);

    ID3D11ShaderResourceView* nullSRV[nbResources] = { nullptr };
    context->PSSetShaderResources(0, nbResources, nullSRV);

    if (drawTransparent)
    {
        // The same resources and constants for forward shaded surfaces, 32 texture, 5 sampler and 3 constant buffer
        // registers up (Lighting.hlsli), so the materials' own keep the low ones. Without what only G-buffer pixels
        // have (SSAO and screen space reflections are per pixel). The depth buffer stays readable (t33, the opaque
        // scene behind a transparent surface, e.g. water depth): it is bound as a read-only depth target
        constexpr UINT ForwardTextures = 32;
        ID3D11ShaderResourceView* forward[nbResources];
        std::copy(std::begin(resources), std::end(resources), forward);
        for (int deferredOnly : { 0, 2, 7, 10 })
        {
            forward[deferredOnly] = nullptr;
        }
        context->PSSetShaderResources(ForwardTextures, nbResources, forward);
        ID3D11SamplerState* samplers[4]{};
        context->PSGetSamplers(0, 4, samplers);
        context->PSSetSamplers(5, 4, samplers);
        context->VSSetSamplers(5, 4, samplers);
        for (ID3D11SamplerState* sampler : samplers)
        {
            if (sampler)
            {
                sampler->Release();
            }
        }
        context->PSSetConstantBuffers(3, 1, m_pPixelConstantBufferData.GetAddressOf());
        // The vertex stage too: lit particles are lit per vertex (Particle_VS)
        context->VSSetShaderResources(ForwardTextures, nbResources, forward);
        context->VSSetConstantBuffers(3, 1, m_pPixelConstantBufferData.GetAddressOf());
        context->OMSetRenderTargets(1, &renderTarget, deviceResources.GetReadOnlyDepthStencil());

        drawTransparent(context);

        context->OMSetRenderTargets(1, &renderTarget, nullptr);
        context->PSSetShaderResources(ForwardTextures, nbResources, nullSRV);
        context->VSSetShaderResources(ForwardTextures, nbResources, nullSRV);
        ID3D11Buffer* nullBuffer = nullptr;
        context->VSSetConstantBuffers(3, 1, &nullBuffer);
    }
    // A probe capture draws the scene several times before the real frame, the lights are needed for all of them
    if (m_captureMode == CaptureMode::Off)
    {
        m_lightsToRender.clear();
    }
}

void PbrRender::RenderLight(const Light* light)
{
    m_lightsToRender.push_back(light);
}
