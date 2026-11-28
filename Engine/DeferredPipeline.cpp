#include "DeferredPipeline.h"
#include <algorithm>
#include "iRender.h"
#include "DeviceResources.h"
#include "Mesh.h"
#include "Matrix.h"
#include "InstanceManager.h"
#include "Texture.h"
#include "ShadowManager.h"
#include "DefaultMaterial.h"
#include "ProfilerManager.h"
#include "TerrainComponent.h"
#include "TerrainRenderer.h"
#include "BillboardRenderer.h"
#include "GpuProfiler.h"
#include "RenderManager.h"
#include "ParticleRenderer.h"

DeferredPipeline::DeferredPipeline()
{
}

void DeferredPipeline::CreateResources(ID3D11Device* device, const Math::Vector2& windowSize)
{
    Render::CreateConstantBuffer(device, sizeof(VertexConstantBuffer), m_pVertexConstantBufferData);

    if (!m_transparentDepthState)
    {
        // Behind opaque surfaces stays hidden, transparent ones don't hide each other (they are sorted)
        D3D11_DEPTH_STENCIL_DESC depthDesc{};
        depthDesc.DepthEnable = TRUE;
        depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        depthDesc.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL; // reverse-Z
        device->CreateDepthStencilState(&depthDesc, m_transparentDepthState.GetAddressOf());

        // The shaders return premultiplied color: rgb = diffuse * alpha + reflections
        D3D11_BLEND_DESC blendDesc{};
        blendDesc.RenderTarget[0].BlendEnable = TRUE;
        blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
        blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        device->CreateBlendState(&blendDesc, m_premultipliedBlendState.GetAddressOf());
        blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
        device->CreateBlendState(&blendDesc, m_additiveBlendState.GetAddressOf());
    }

    D3D11_TEXTURE2D_DESC textureDesc = {};
    textureDesc.Width = static_cast<UINT>(windowSize.x);
    textureDesc.Height = static_cast<UINT>(windowSize.y);
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    textureDesc.CPUAccessFlags = 0;
    textureDesc.MiscFlags = 0;
    textureDesc.Format = DXGI_FORMAT_R32G32B32A32_UINT;

    device->CreateTexture2D(&textureDesc, nullptr, m_gBufferTexture.GetAddressOf());
    device->CreateRenderTargetView(m_gBufferTexture.Get(), nullptr, m_gBufferRTV.GetAddressOf());
    device->CreateShaderResourceView(m_gBufferTexture.Get(), nullptr, m_gBufferSRV.GetAddressOf());
}

void DeferredPipeline::RenderGBuffer(
    ID3D11DeviceContext* context,
    const DeviceResources& deviceResources,
    const InstanceManager& instanceManager,
    const ShadowManager& shadowmanager,
    Math::Vector2 viewportSize,
    bool frustumCull
    )
{
    ProfileFunction
    D3D11_VIEWPORT viewport{};
    viewport.Width = viewportSize.x;
    viewport.Height = viewportSize.y;
    viewport.MaxDepth = 1.0f;
    context->RSSetViewports(1, &viewport);
    // The back buffer is cleared once per frame in RenderManager::Render. Passes after it (the prefab editor's view)
    // must not clear it, a fullscreen game is already drawn there
    context->ClearDepthStencilView(deviceResources.GetDepthStencil(),D3D11_CLEAR_DEPTH, 0.0f, 0);
    context->OMSetDepthStencilState(deviceResources.GetDepthState(), 0);

    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->OMSetBlendState(deviceResources.GetDefaultBlendState(), Math::Vector4(0, 0, 0, 1).Data(), 0xffffffff);
    ID3D11RenderTargetView* renderTargets[1]{ m_gBufferRTV.Get() };
    context->OMSetRenderTargets(1, renderTargets, deviceResources.GetDepthStencil());
    context->ClearRenderTargetView(m_gBufferRTV.Get(), Math::Vector4(0, 0, 0, 0).Data());

    m_vertexConstantBuffer.viewProjection = Render::GetViewProjectionMatrix();
    m_vertexConstantBuffer.cameraPos = Math::Vector4(Render::GetCameraPosition(),1.0f);
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, m_pVertexConstantBufferData, &m_vertexConstantBuffer, context);


    // Side planes of the view: w + x, w - x, w + y, w - y >= 0. The camera's view projection is stored transposed for
    // the shaders, so clip x, y, w are rows 0, 1, 3 here. The planes meet at the camera and also drop what is behind
    // it. Depth isn't tested, far geometry still lights probes
    float planes[4][4] = {};
    for (int plane = 0; plane < 4; plane++)
    {
        const int axis = plane / 2;
        const float sign = plane % 2 == 0 ? 1.0f : -1.0f;
        for (int i = 0; i < 4; i++)
        {
            planes[plane][i] = m_vertexConstantBuffer.viewProjection.data[3][i] + sign * m_vertexConstantBuffer.viewProjection.data[axis][i];
        }
    }
    // Normalized, so a sphere's distance can be compared with its radius
    for (float* plane : planes)
    {
        const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
        if (length > 0.0f)
        {
            for (int i = 0; i < 4; i++)
            {
                plane[i] /= length;
            }
        }
    }
    const auto outsideView = [&planes](const InstanceManager::InstanceData& data)
    {
        // Unbounded batches (static buffers, billboards) are always drawn
        if (data.BoundsMin.x == -FLT_MAX || data.BoundsMax.x == FLT_MAX)
        {
            return false;
        }
        for (const float* plane : planes)
        {
            // The corner of the box furthest along the plane's normal
            const float x = plane[0] >= 0.0f ? data.BoundsMax.x : data.BoundsMin.x;
            const float y = plane[1] >= 0.0f ? data.BoundsMax.y : data.BoundsMin.y;
            const float z = plane[2] >= 0.0f ? data.BoundsMax.z : data.BoundsMin.z;
            if (plane[0] * x + plane[1] * y + plane[2] * z + plane[3] < 0.0f)
            {
                return true;
            }
        }
        return false;
    };
    // The whole box inside every plane: its instances need no test of their own
    const auto insideView = [&planes](const InstanceManager::InstanceData& data)
    {
        for (const float* plane : planes)
        {
            const float x = plane[0] >= 0.0f ? data.BoundsMin.x : data.BoundsMax.x;
            const float y = plane[1] >= 0.0f ? data.BoundsMin.y : data.BoundsMax.y;
            const float z = plane[2] >= 0.0f ? data.BoundsMin.z : data.BoundsMax.z;
            if (plane[0] * x + plane[1] * y + plane[2] * z + plane[3] < 0.0f)
            {
                return false;
            }
        }
        return true;
    };
    const auto sphereOutside = [&planes](const Math::Vector3& center, float radius)
    {
        for (const float* plane : planes)
        {
            if (plane[0] * center.x + plane[1] * center.y + plane[2] * center.z + plane[3] < -radius)
            {
                return true;
            }
        }
        return false;
    };

    const auto& instances = instanceManager.GetInstances();
    // The list is sorted by material: a run of one material's batches is drawn with it bound once
    DefaultMaterial* batchMaterial = nullptr;
    DefaultMaterial::Batch batch;
    const auto endBatch = [&]()
    {
        if (batchMaterial)
        {
            batchMaterial->EndBatch(context, deviceResources, batch);
            batchMaterial = nullptr;
        }
    };
    for (const auto& [instance, matrixes] : instances)
    {
        if (outsideView(matrixes))
        {
            continue;
        }
        if (instance.Material)
        {
            // Drawn after the lighting, see RenderTransparent
            if (instance.IsMesh() && instance.Material->IsTransparent())
            {
                continue;
            }
            auto* material = instance.IsMesh() ? dynamic_cast<DefaultMaterial*>(instance.Material.get()) : nullptr;
            if (material && instance.GetMesh())
            {
                if (material != batchMaterial)
                {
                    endBatch();
                    batchMaterial = material;
                    material->BeginBatch(context, deviceResources, batch, false, instance.GetMesh().get());
                }
                // Batches reach across the level (every copy of a mesh, 32 m tree buckets), their instances out of
                // view are dropped one by one
                InstanceManager::InstanceData culled;
                const auto result = insideView(matrixes) ? InstanceManager::CullResult::All
                    : instanceManager.CullInstances(context, *instance.GetMesh(), matrixes, culled, sphereOutside);
                if (result == InstanceManager::CullResult::None)
                {
                    continue;
                }
                const InstanceManager::InstanceData& drawn = result == InstanceManager::CullResult::Some ? culled : matrixes;
                material->DrawInBatch(context, batch, *instance.GetMesh(), drawn, drawn.FirstInstance, drawn.CurrentInstanceCount);
                continue;
            }
            endBatch();
            if (instance.IsMesh())
            {
                instance.Material->Render(context, deviceResources, instance.GetMesh(), matrixes);
            }
            else if (instance.IsBillboard())
            {
                RenderManager::GetInstance()->m_billboardRenderer.Render(context, deviceResources, instance.GetBillboard(), std::dynamic_pointer_cast<DefaultMaterial>(instance.Material), matrixes);
            }
        }
    }

    endBatch();

    // Terrain patches and grass (CDLOD, culled against this pass's camera). Probe captures skip the grass
    {
        GpuScope(context, "Terrain + grass");
        TerrainRenderer::Render(context, deviceResources, instanceManager.m_terrainsToRender, !frustumCull);
    }

    // Opaque (alpha cut) particle systems, lit by the deferred pass like meshes. Not in reflection probe captures
    if (!frustumCull)
    {
        std::vector<ParticleRenderer::Batch*> opaque = ParticleRenderer::GetOpaque(instanceManager.m_particlesToRender);
        const Math::Matrix& viewProjection = Render::GetViewProjectionMatrix();
        opaque.erase(std::remove_if(opaque.begin(), opaque.end(), [&viewProjection](ParticleRenderer::Batch* system) { return ParticleRenderer::IsOutsideView(viewProjection, *system); }), opaque.end());
        if (!opaque.empty())
        {
            GpuScope(context, "Opaque particles");
            context->OMSetDepthStencilState(deviceResources.GetDepthState(), 0);
            context->OMSetBlendState(deviceResources.GetDefaultBlendState(), Math::Vector4(0, 0, 0, 1).Data(), 0xffffffff);
            ParticleRenderer::Upload(context, opaque);
            for (ParticleRenderer::Batch* system : opaque)
            {
                ParticleRenderer::Draw(context, deviceResources, *system, ParticleRenderer::Pass::GBuffer);
            }
            context->RSSetState(deviceResources.GetBackfaceCullingRasterizer());
        }
    }
}

void DeferredPipeline::RenderTransparent(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const InstanceManager& instanceManager)
{
    ProfileFunction
    struct Item
    {
        DefaultMaterial* Material;
        std::shared_ptr<Mesh> Mesh;
        const InstanceManager::InstanceData* Data;
        UINT First;
        UINT Count;
        float DistanceSquared;
        // Set for particle batches (no material or mesh), drawn by ParticleRenderer (First / Count: a run)
        const ParticleRenderer::Batch* Particles = nullptr;
        int Order = 0; // place among the same effect's items
    };
    const Math::Vector3 camera = Render::GetCameraPosition();
    const auto distanceSquared = [&camera](const Math::Vector3& point)
    {
        const Math::Vector3 d = point - camera;
        return d.x * d.x + d.y * d.y + d.z * d.z;
    };

    const auto& instances = instanceManager.GetInstances();
    std::vector<Item> items;
    for (const auto& [instance, data] : instances)
    {
        auto* material = instance.IsMesh() && instance.Material && instance.Material->IsTransparent() ? dynamic_cast<DefaultMaterial*>(instance.Material.get()) : nullptr;
        if (!material || data.CurrentInstanceCount == 0 || !instance.GetMesh())
        {
            continue;
        }
        // One item per instance, so instances of a batch sort among the others. Static buffers have no positions
        // and are drawn as a whole, at their box's center
        if (data.Positions.size() >= data.CurrentInstanceCount)
        {
            for (UINT i = 0; i < data.CurrentInstanceCount; i++)
            {
                items.push_back({ material, instance.GetMesh(), &data, data.FirstInstance + i, 1, distanceSquared(data.Positions[i]) });
            }
        }
        else
        {
            const bool bounded = data.BoundsMin.x != -FLT_MAX && data.BoundsMax.x != FLT_MAX;
            const float distance = bounded ? distanceSquared((data.BoundsMin + data.BoundsMax) * 0.5f) : 0.0f;
            items.push_back({ material, instance.GetMesh(), &data, data.FirstInstance, data.CurrentInstanceCount, distance });
        }
    }
    // Particle systems sort among the meshes by their box's center, their particles are sorted inside the system.
    // Systems outside the camera's side planes are skipped
    std::vector<ParticleRenderer::Batch*> particleSystems;
    {
        const Math::Matrix& viewProjection = Render::GetViewProjectionMatrix();
        Math::Vector4 planes[4];
        for (int plane = 0; plane < 4; plane++)
        {
            const int axis = plane / 2;
            const float sign = plane % 2 == 0 ? 1.0f : -1.0f;
            float* p = &planes[plane].x;
            for (int i = 0; i < 4; i++)
            {
                p[i] = viewProjection.data[3][i] + sign * viewProjection.data[axis][i];
            }
        }
        for (ParticleRenderer::Batch* system : instanceManager.m_particlesToRender)
        {
            // Opaque batches were drawn into the G-buffer
            if (system->Particles.empty() || system->IsOpaque())
            {
                continue;
            }
            const Math::Vector3& low = system->BoundsMin;
            const Math::Vector3& high = system->BoundsMax;
            bool outside = false;
            for (const Math::Vector4& plane : planes)
            {
                // The box corner furthest along the plane's normal
                const float x = plane.x >= 0.0f ? high.x : low.x;
                const float y = plane.y >= 0.0f ? high.y : low.y;
                const float z = plane.z >= 0.0f ? high.z : low.z;
                if (plane.x * x + plane.y * y + plane.z * z + plane.w < 0.0f)
                {
                    outside = true;
                    break;
                }
            }
            if (outside)
            {
                continue;
            }
            particleSystems.push_back(system);
            // An effect sorts as one at its object, its batches (or runs of particles) in the order
            // EffectComponent::UpdateDrawOrder gave them (Order, ties below)
            Item item{ nullptr, nullptr, nullptr, 0, UINT32_MAX, distanceSquared(system->HasSortCenter ? system->SortCenter : (low + high) * 0.5f) };
            item.Particles = system;
            item.Order = system->SortOrder;
            if (system->Runs.empty())
            {
                items.push_back(item);
            }
            for (const ParticleRenderer::Batch::Run& run : system->Runs)
            {
                item.First = run.First;
                item.Count = run.Count;
                item.Order = run.Order;
                items.push_back(item);
            }
        }
    }
    if (items.empty())
    {
        return;
    }
    // Back to front, so nearer surfaces blend over further ones
    // One effect's batches share a distance and keep their emitter order (later emitters on top)
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b)
    {
        if (a.DistanceSquared != b.DistanceSquared)
        {
            return a.DistanceSquared > b.DistanceSquared;
        }
        return a.Particles && b.Particles && a.Particles->HasSortCenter && b.Particles->HasSortCenter && a.Order < b.Order;
    });

    // Project shaders may read the scene behind them. The target is being drawn into, they read a copy of it
    constexpr UINT SceneColorSlot = 51;
    const bool copySceneColor = std::any_of(items.begin(), items.end(), [](const Item& item) { return item.Material && item.Material->GetShader() != nullptr || item.Particles && item.Particles->UsesShader(); });
    auto copyScene = [&]()
    {
        Microsoft::WRL::ComPtr<ID3D11Resource> targetResource;
        deviceResources.GetRenderTarget()->GetResource(targetResource.GetAddressOf());
        Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
        if (SUCCEEDED(targetResource.As(&target)))
        {
            D3D11_TEXTURE2D_DESC desc;
            target->GetDesc(&desc);
            D3D11_TEXTURE2D_DESC existing{};
            if (m_sceneColorTexture)
            {
                m_sceneColorTexture->GetDesc(&existing);
            }
            if (!m_sceneColorTexture || existing.Width != desc.Width || existing.Height != desc.Height || existing.Format != desc.Format)
            {
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                desc.MiscFlags = 0;
                desc.CPUAccessFlags = 0;
                desc.Usage = D3D11_USAGE_DEFAULT;
                m_sceneColorSRV.Reset();
                m_sceneColorTexture.Reset();
                ID3D11Device* device = nullptr;
                context->GetDevice(&device);
                if (device && SUCCEEDED(device->CreateTexture2D(&desc, nullptr, m_sceneColorTexture.GetAddressOf())))
                {
                    device->CreateShaderResourceView(m_sceneColorTexture.Get(), nullptr, m_sceneColorSRV.GetAddressOf());
                }
                if (device)
                {
                    device->Release();
                }
            }
            if (m_sceneColorTexture)
            {
                ID3D11ShaderResourceView* nullView = nullptr;
                context->PSSetShaderResources(SceneColorSlot, 1, &nullView);
                context->CopyResource(m_sceneColorTexture.Get(), target.Get());
                context->PSSetShaderResources(SceneColorSlot, 1, m_sceneColorSRV.GetAddressOf());
            }
        }
    };
    if (copySceneColor)
    {
        copyScene();
    }

    // Passes since the G-buffer (post processing) changed these
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, m_pVertexConstantBufferData, &m_vertexConstantBuffer, context);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->OMSetDepthStencilState(m_transparentDepthState.Get(), 0);
    const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    if (!particleSystems.empty())
    {
        GpuScope(context, "Particle upload");
        ParticleRenderer::Upload(context, particleSystems);
    }
    DefaultMaterial::BlendModeType currentMode = DefaultMaterial::NumBlendModes;
    bool drawnSinceCopy = false;
    for (const Item& item : items)
    {
        // Refracting particles (heat haze, shock waves) bend what is in front of the opaque scene too: smoke and fire
        // drawn before them would otherwise turn into holes showing the scene behind
        if (item.Particles && drawnSinceCopy && item.Particles->UsesShader() && item.Particles->Material->GetShader()->ReadsSceneColor())
        {
            copyScene();
            drawnSinceCopy = false;
        }
        drawnSinceCopy = true;
        const DefaultMaterial::BlendModeType mode = item.Particles
            ? (item.Particles->IsAdditive() ? DefaultMaterial::Additive : DefaultMaterial::Transparent)
            : item.Material->GetBlendMode();
        if (mode != currentMode)
        {
            context->OMSetBlendState(mode == DefaultMaterial::Additive ? m_additiveBlendState.Get() : m_premultipliedBlendState.Get(), blendFactor, 0xffffffff);
            currentMode = mode;
        }
        if (item.Particles)
        {
            ParticleRenderer::Draw(context, deviceResources, *item.Particles, ParticleRenderer::Pass::Transparent, nullptr, item.First, item.Count);
            continue;
        }
        item.Material->RenderTransparent(context, deviceResources, item.Mesh, *item.Data, item.First, item.Count);
    }
    context->OMSetBlendState(deviceResources.GetDefaultBlendState(), blendFactor, 0xffffffff);
    context->OMSetDepthStencilState(deviceResources.GetDepthState(), 0);
    context->RSSetState(deviceResources.GetBackfaceCullingRasterizer());
    if (copySceneColor)
    {
        ID3D11ShaderResourceView* nullView = nullptr;
        context->PSSetShaderResources(SceneColorSlot, 1, &nullView);
    }
}

ID3D11ShaderResourceView* DeferredPipeline::GetSRV() const
{
    return m_gBufferSRV.Get();
}

void DeferredPipeline::ReleaseResources()
{
    m_gBufferTexture->Release();
    m_gBufferRTV->Release();
    m_gBufferSRV->Release();
}
