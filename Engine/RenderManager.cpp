#include "Shader.h"
#include "RenderManager.h"
#include "GpuProfiler.h"
#include "ProfilerManager.h"
#include "DefaultMaterial.h"
#include "TerrainRenderer.h"
#include "GpuSkinning.h"
#include "BrushComponent.h"
#ifdef EDITOR
#include <Thumbnail.h>
#endif // EDITOR
RenderManager::RenderManager()
{
#if defined(_DEBUG)
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
#endif

    m_windowsManager.CreateDesktopWindow();
    HWND windowHandle = m_windowsManager.GetWindowHandle();
    Math::Vector2 windowSize = m_windowsManager.GetWindowSize();

    m_deviceResources.CreateResources(windowHandle, windowSize);
    ID3D11Device* device = m_deviceResources.GetDevice();
    LockedContext lockedContext = m_deviceResources.GetLockedDeviceContext();
    ID3D11DeviceContext* context = lockedContext.GetContext();

    m_guiManager.CreateResources(device, windowHandle, context);
    m_deferredPipeline.CreateResources(device, windowSize);
    m_pbrRender.CreateResources(device);
    m_ssao.CreateResources(device);
    m_bloom.CreateResources(device);
    m_tonemapper.CreateResources(device);
    m_ssr.CreateResources(device);
    m_reflectionProbeManager.CreateResources(device);
    m_irradianceVolumeManager.CreateResources(device);
    m_skyboxManager.CreateResources(context, device);
    //m_cloudGenerator.CreateResources(device);
    m_shadowManager.CreateResources(device);
    m_lineRenderer.CreateResources(device);
    m_FXAA.CreateResources(device);
    m_guizmoRenderer.CreateResources(device);
    m_billboardRenderer.CreateResources(device);

    DefaultMaterial::CreateResources(device);
    TerrainRenderer::CreateResources(device);
    GpuSkinning::CreateResources(device);
#ifdef EDITOR
    Thumbnail::CreateResources(device);
#endif // EDITOR

    ID3D11SamplerState* samplers[5] = {
        m_deviceResources.GetDefaultSamplerState(),
        m_shadowManager.GetShadowCompareSamplerState(),
        m_skyboxManager.GetCubeSamplerState(),
        m_deviceResources.GetClampSamplerState(),
        m_deviceResources.GetPointSamplerState()
    };
    context->PSSetSamplers(0, 5, samplers);
    m_camera = std::make_unique<PerspectiveCamera>(90.0f, 0.1f, 2000.0f, windowSize);
    // A small near clip: a reflection probe a few centimeters from a wall has to see the wall, not through it
    m_captureCamera = std::make_unique<PerspectiveCamera>(90.0f, 0.01f, 2000.0f, Math::Vector2(1.0f, 1.0f));
    OnViewportResize(Math::Vector2(0.0f, 0.0f), windowSize);
}

void RenderManager::OnWindowResize(Math::Vector2 newSize)
{
    m_deviceResources.ReleaseBackBuffer();
    m_deviceResources.ResizeSwapchain();
    m_deviceResources.ConfigureBackBuffer(newSize);
}

void RenderManager::OnViewportResize(Math::Vector2 topLeft, Math::Vector2 newSize)
{
    // A minimized window or a collapsed viewport has no size, render targets can not be created for it.
    // The current ones are kept until there is a real size again
    if (newSize.x < 1.0f || newSize.y < 1.0f)
    {
        return;
    }
    m_deviceResources.ReleaseViewport();
    m_deferredPipeline.ReleaseResources();
    
    m_deviceResources.ConfigureViewport(newSize);
    m_deferredPipeline.CreateResources(m_deviceResources.GetDevice(), newSize);
    m_ssao.ReleaseResources();
    m_ssao.CreateTargets(m_deviceResources.GetDevice(), newSize);
    m_bloom.ReleaseResources();
    m_bloom.CreateTargets(m_deviceResources.GetDevice(), newSize);
    m_tonemapper.ReleaseResources();
    m_tonemapper.CreateTargets(m_deviceResources.GetDevice(), newSize);
    m_ssr.ReleaseResources();
    m_ssr.CreateTargets(m_deviceResources.GetDevice(), newSize);
    m_camera->UpdateAspectRatio(newSize);

    m_currentViewportSize = newSize;
    m_currentViewportPos = topLeft;
    m_targetSize = newSize;
}

void RenderManager::Render()
{
    // Project shaders saved since the last check are recompiled before anything draws with them
    Shader::HotReload();
    LockedContext lockedContext = m_deviceResources.GetLockedDeviceContext();
    ID3D11DeviceContext* context = lockedContext.GetContext();
    GpuProfiler::Get().BeginFrame(context);
    // Once per frame: later passes in the same frame (RenderView) draw into their own targets
    context->ClearRenderTargetView(m_deviceResources.GetBackBufferTarget(), Math::Vector4(0, 0, 0, 1).Data());
    {
        GpuScope(context, "Sky cube map");
        m_skyboxManager.RenderCubeMap(context, m_deviceResources.GetDevice());
    }
    m_camera->CreateViewAndPerspective();
    {
        CpuScope("Instance upload");
        GpuScope(context, "Instance upload");
        m_instanceManager.Map(context, m_deviceResources.GetDevice());
    }
    // Before the frame's own G-buffer, the instances are cleared after it. The capture is drawn in the top left corner
    // of the frame's targets, a viewport smaller than that waits
    // The GI volume bakes first, reflection probes wait for it and are baked again when it is done, so their
    // captures include its bounced light
    // Brushes hidden in the level builder (ceilings) would be missing from the captures, they wait
    const bool brushesHidden = BrushComponent::IsEditorHiding();
    const IrradianceVolumeManager::BakeJob volumeJob = m_irradianceVolumeManager.Update(context);
    const bool bakeVolume = (!volumeJob.Probes.empty() || volumeJob.EndsPass) && !brushesHidden;
    const ReflectionProbeManager::CaptureJob probeJob = m_reflectionProbeManager.Update(!m_irradianceVolumeManager.IsBaking() && !brushesHidden);
    const bool captureProbe = probeJob.Probe && m_currentViewportSize.x >= ReflectionProbeManager::CaptureSize && m_currentViewportSize.y >= ReflectionProbeManager::CaptureSize;

    // Reflection probe captures get shadows that cover them (see ShadowManager::BakeArea). The GI volume traces
    // shadow rays instead
    ShadowManager::BakeArea bakeArea;
    bool hasBakeArea = false;
    Math::Vector3 volumeMin, volumeMax;
    const bool hasVolume = m_irradianceVolumeManager.GetBox(volumeMin, volumeMax);
    if (captureProbe)
    {
        const Math::Vector3 center = probeJob.Probe->Position + probeJob.Probe->BoxOffset;
        bakeArea.FocusMin = center - probeJob.Probe->Extents;
        bakeArea.FocusMax = center + probeJob.Probe->Extents;
        // The probe sees past its box, the GI box usually covers the level
        bakeArea.BoundsMin = center - probeJob.Probe->Extents * 2.0f;
        bakeArea.BoundsMax = center + probeJob.Probe->Extents * 2.0f;
        if (hasVolume)
        {
            bakeArea.BoundsMin = Math::Vector3(std::min(bakeArea.BoundsMin.x, volumeMin.x), std::min(bakeArea.BoundsMin.y, volumeMin.y), std::min(bakeArea.BoundsMin.z, volumeMin.z));
            bakeArea.BoundsMax = Math::Vector3(std::max(bakeArea.BoundsMax.x, volumeMax.x), std::max(bakeArea.BoundsMax.y, volumeMax.y), std::max(bakeArea.BoundsMax.z, volumeMax.z));
        }
        hasBakeArea = true;
    }
    {
        CpuScope("Shadows (submit)");
        GpuScope(context, "Shadows");
        m_shadowManager.DrawShadowDepth(context, m_instanceManager, m_pbrRender.GetLightsToRender(), hasBakeArea ? &bakeArea : nullptr);
    }

    if (bakeVolume)
    {
        // Ray traced in compute shaders through the static scene, see IrradianceVolumeManager
        m_irradianceVolumeManager.TraceProbes(context, volumeJob, m_pbrRender.GetLightsToRender(), m_skyboxManager);
        m_irradianceVolumeManager.FinishJob(context, volumeJob);
    }
    if (m_irradianceVolumeManager.ConsumeBakeFinished())
    {
        m_reflectionProbeManager.RequestBakeAll();
    }
    if (captureProbe)
    {
        CaptureReflectionProbe(context, probeJob);
    }
    {
        CpuScope("G-buffer (submit)");
        GpuScope(context, "G-buffer");
        m_deferredPipeline.RenderGBuffer(context, m_deviceResources, m_instanceManager, m_shadowManager, m_currentViewportSize);
    }
    {
        GpuScope(context, "Skybox");
        m_skyboxManager.RenderSkybox(context, m_deviceResources.GetRenderTarget());
    }
    //m_cloudGenerator.Render(context, m_deviceResources, m_skyboxManager);
    {
        GpuScope(context, "SSAO");
        m_ssao.Process(context, m_deviceResources, m_deferredPipeline);
    }
    ID3D11ShaderResourceView* reflections = nullptr;
    {
        GpuScope(context, "SSR");
        reflections = m_ssr.Process(context, m_deviceResources, m_deferredPipeline);
    }
    {
        CpuScope("Lighting + transparent (submit)");
        GpuScope(context, "Lighting + transparent");
        m_pbrRender.Process(context, m_deviceResources, m_deferredPipeline, m_skyboxManager, m_shadowManager, m_ssao.GetSRV(), reflections, m_reflectionProbeManager, m_irradianceVolumeManager,
            [this](ID3D11DeviceContext* transparentContext) { GpuScope(transparentContext, "Transparent"); m_deferredPipeline.RenderTransparent(transparentContext, m_deviceResources, m_instanceManager); });
    }
    // Static instances are queued per frame, kept until the transparent pass above
    m_instanceManager.Clear();
    {
        GpuScope(context, "Post (SSR copy, bloom, tonemap, FXAA)");
        // Before FXAA and the editor lines, so reflections only show the lit scene
        m_ssr.EndFrame(context, m_deviceResources);
        ID3D11ShaderResourceView* bloom = m_bloom.Process(context, m_deviceResources);
        m_tonemapper.Process(context, m_deviceResources, bloom, m_bloom.GetMipCount());
        m_FXAA.Process(context, m_deviceResources, m_tonemapper.GetSRV());
    }
    {
        GpuScope(context, "Editor lines + gizmos");
        m_lineRenderer.Render(context, m_deviceResources);
        m_guizmoRenderer.Render(context, m_deviceResources);
    }

#ifdef EDITOR
    ID3D11RenderTargetView* renderTarget[] = { m_deviceResources.GetBackBufferTarget() };
    context->OMSetRenderTargets(1, renderTarget, nullptr);
#endif
}

void RenderManager::RenderView(ViewTarget& target)
{
    ProfileFunction
    LockedContext lockedContext = m_deviceResources.GetLockedDeviceContext();
    ID3D11DeviceContext* context = lockedContext.GetContext();
    GpuScope(context, "Second view (prefab / RenderView)");
    ID3D11Device* device = m_deviceResources.GetDevice();

    // The view's own resolution: the viewport rectangle swapped in by the caller (the prefab panel)
    const Math::Vector2 size(std::clamp(std::floor(m_currentViewportSize.x), 1.0f, 16384.0f), std::clamp(std::floor(m_currentViewportSize.y), 1.0f, 16384.0f));
    const bool created = m_viewPipeline != nullptr;
    if (!created)
    {
        m_viewPipeline = std::make_unique<ViewPipeline>();
        m_viewPipeline->Ssao.CreateResources(device);
        m_viewPipeline->BloomPass.CreateResources(device);
        m_viewPipeline->TonemapPass.CreateResources(device);
    }
    ViewPipeline& view = *m_viewPipeline;
    m_deviceResources.SwapViewportTargets(view.Targets);
    if (!created || view.Size.x != size.x || view.Size.y != size.y)
    {
        if (created)
        {
            m_deviceResources.ReleaseViewport();
            view.Deferred.ReleaseResources();
            view.Ssao.ReleaseResources();
            view.BloomPass.ReleaseResources();
            view.TonemapPass.ReleaseResources();
        }
        m_deviceResources.ConfigureViewport(size);
        view.Deferred.CreateResources(device, size);
        view.Ssao.CreateTargets(device, size);
        view.BloomPass.CreateTargets(device, size);
        view.TonemapPass.CreateTargets(device, size);
        view.Size = size;
    }

    // Drawn by ImGui last frame at the latest
    target.PreviousSRV.Reset();
    target.PreviousTexture.Reset();
    Microsoft::WRL::ComPtr<ID3D11Resource> postResource;
    m_deviceResources.GetPostRenderTarget()->GetResource(postResource.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Texture2D> postTexture;
    D3D11_TEXTURE2D_DESC desc{};
    bool ready = SUCCEEDED(postResource.As(&postTexture));
    if (ready)
    {
        postTexture->GetDesc(&desc);
        D3D11_TEXTURE2D_DESC existing{};
        if (target.Texture)
        {
            target.Texture->GetDesc(&existing);
        }
        if (!target.Texture || existing.Width != desc.Width || existing.Height != desc.Height || existing.Format != desc.Format)
        {
            D3D11_TEXTURE2D_DESC targetDesc = desc;
            targetDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            targetDesc.MiscFlags = 0;
            target.PreviousSRV = std::move(target.SRV);
            target.PreviousTexture = std::move(target.Texture);
            if (FAILED(device->CreateTexture2D(&targetDesc, nullptr, target.Texture.GetAddressOf())) ||
                FAILED(device->CreateShaderResourceView(target.Texture.Get(), nullptr, target.SRV.GetAddressOf())))
            {
                target.Texture.Reset();
                target.SRV.Reset();
                ready = false;
            }
        }
    }

    if (ready)
    {
        m_camera->CreateViewAndPerspective();
        m_instanceManager.Map(context, device);
        m_shadowManager.DrawShadowDepth(context, m_instanceManager, m_pbrRender.GetLightsToRender(), nullptr, false);
        view.Deferred.RenderGBuffer(context, m_deviceResources, m_instanceManager, m_shadowManager, size);
        m_skyboxManager.RenderSkybox(context, m_deviceResources.GetRenderTarget());
        view.Ssao.Process(context, m_deviceResources, view.Deferred);
        m_pbrRender.SetIsolated(true);
        m_pbrRender.Process(context, m_deviceResources, view.Deferred, m_skyboxManager, m_shadowManager, view.Ssao.GetSRV(), nullptr, m_reflectionProbeManager, m_irradianceVolumeManager,
            [&view, this](ID3D11DeviceContext* transparentContext) { view.Deferred.RenderTransparent(transparentContext, m_deviceResources, m_instanceManager); });
        m_pbrRender.SetIsolated(false);
        ID3D11ShaderResourceView* bloom = view.BloomPass.Process(context, m_deviceResources);
        view.TonemapPass.Process(context, m_deviceResources, bloom, view.BloomPass.GetMipCount(), true);
        m_FXAA.Process(context, m_deviceResources, view.TonemapPass.GetSRV(), true);
        m_lineRenderer.Render(context, m_deviceResources, true);
        m_guizmoRenderer.Render(context, m_deviceResources);
        context->CopyResource(target.Texture.Get(), postTexture.Get());
    }
    m_instanceManager.Clear();
    // Unbind the view's targets before they are swapped out (the scene's are bound again by the next frame's passes)
    ID3D11ShaderResourceView* nullViews[8] = {};
    context->PSSetShaderResources(0, 8, nullViews);
    m_deviceResources.SwapViewportTargets(view.Targets);
#ifdef EDITOR
    ID3D11RenderTargetView* renderTarget[] = { m_deviceResources.GetBackBufferTarget() };
    context->OMSetRenderTargets(1, renderTarget, nullptr);
#endif
}

void RenderManager::RenderCaptureFace(ID3D11DeviceContext* context, const Math::Vector3& position, int face, float size, bool lit)
{
    // Face order and up vectors of a D3D cube map: +X, -X, +Y, -Y, +Z, -Z
    const Math::Vector3 directions[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
    const Math::Vector3 ups[6] = { {0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0} };

    // Camera world matrix (rows right, up, forward, position), its inverse is the look-to view of the face
    const Math::Vector3 forward = directions[face];
    const Math::Vector3 right = ups[face].Cross(forward).GetNormal();
    const Math::Vector3 up = forward.Cross(right);
    Math::Matrix& world = m_camera->GetWorldMatrix();
    world = Math::Matrix();
    world.data[0][0] = right.x;   world.data[0][1] = right.y;   world.data[0][2] = right.z;
    world.data[1][0] = up.x;      world.data[1][1] = up.y;      world.data[1][2] = up.z;
    world.data[2][0] = forward.x; world.data[2][1] = forward.y; world.data[2][2] = forward.z;
    world.data[3][0] = position.x; world.data[3][1] = position.y; world.data[3][2] = position.z;
    world.data[3][3] = 1.0f;
    m_camera->CreateViewAndPerspective();

    m_deferredPipeline.RenderGBuffer(context, m_deviceResources, m_instanceManager, m_shadowManager, Math::Vector2(size, size), true);
    if (lit)
    {
        m_skyboxManager.RenderSkybox(context, m_deviceResources.GetRenderTarget());
        m_pbrRender.Process(context, m_deviceResources, m_deferredPipeline, m_skyboxManager, m_shadowManager, nullptr, nullptr, m_reflectionProbeManager, m_irradianceVolumeManager);
    }
}

void RenderManager::CaptureReflectionProbe(ID3D11DeviceContext* context, const ReflectionProbeManager::CaptureJob& job)
{
    ProfileFunction
    std::swap(m_camera, m_captureCamera);
    // The first bounce sees direct light only, later ones add the light of the probes baked before
    m_pbrRender.SetCaptureMode(job.Bounce == 0 ? PbrRender::CaptureMode::DirectLight : PbrRender::CaptureMode::WithProbes);
    for (int face = 0; face < 6; face++)
    {
        RenderCaptureFace(context, job.Probe->Position, face, static_cast<float>(ReflectionProbeManager::CaptureSize));
        m_reflectionProbeManager.CopyCaptureFace(context, m_deviceResources.GetRenderTarget(), face);
    }
    m_pbrRender.SetCaptureMode(PbrRender::CaptureMode::Off);
    std::swap(m_camera, m_captureCamera);
    m_reflectionProbeManager.FinishCapture(context, job);
}

void RenderManager::Present()
{
    {
        LockedContext lockedContext = m_deviceResources.GetLockedDeviceContext();
        GpuProfiler::Get().EndFrame(lockedContext.GetContext());
    }
    m_deviceResources.Present();
}