#include "ShadowManager.h"
#include "InstanceManager.h"
#include "iRender.h"
#include "ProfilerManager.h"
#include "Mesh.h"
#include "SceneManager.h"
#include "MathFunctions.h"
#include "Light.h"
#include "RenderManager.h"
#include "DxMathUtils.h"
#include "DefaultMaterial.h"
#include "Texture.h"
#include "TerrainRenderer.h"
#include "GpuProfiler.h"
#include "ParticleRenderer.h"
#include <DirectXMath.h>
#include <algorithm>
ShadowManager::ShadowManager()
{}

namespace
{
    // ShadowDither_PS's constant buffer
    struct DitherConstants
    {
        Math::Vector4 Color;
        float TexelDensity;
        float WorldSpaceUV;
        Math::Vector2 UVOffset;
        float HasAlbedo;
        float Padding[3];
    };
    static_assert((sizeof(DitherConstants) % 16) == 0, "Constant Buffer size must be 16-byte aligned");
}

void ShadowManager::CreateResources(ID3D11Device* device)
{
    // One slice more for the bake shadow
    CreateShadowArray(device, CascadeResolution, CascadeCount + 1, false, m_sunShadowResourceView, m_sunShadowSliceViews);

    D3D11_INPUT_ELEMENT_DESC vertexLayout[] = {
        { "POSITION",   0, DXGI_FORMAT_R32G32B32_FLOAT      , 0, 0,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "TEXCOORD",   0, DXGI_FORMAT_R32G32_FLOAT         , 0, 16, D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "NORMAL",     0, DXGI_FORMAT_R32G32B32_FLOAT      , 0, 24, D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "Transform",  0, DXGI_FORMAT_R32G32B32A32_FLOAT   , 1, 0,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "Transform",  1, DXGI_FORMAT_R32G32B32A32_FLOAT   , 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "Transform",  2, DXGI_FORMAT_R32G32B32A32_FLOAT   , 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "Transform",  3, DXGI_FORMAT_R32G32B32A32_FLOAT   , 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 }
    };

    ThrowIfFailed(Render::CreateVertexShader(device, "ShadowDepth_VS.cso", &m_pVertexShader, vertexLayout, ARRAYSIZE(vertexLayout), &m_pInputLayout));
    ThrowIfFailed(Render::CreatePixelShader(device, "PureWhite_PS.cso", &m_pPixelShader));
    // A matrix and a position: the size of Spectral.hlsli's SpectralCamera, which project shaders with a vertex stage
    // (wind) read when they draw into a shadow map (DefaultMaterial::DrawShadowWithShader)
    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(Math::Matrix) + sizeof(Math::Vector4), m_pVertexConstantBufferData));
    ThrowIfFailed(Render::CreatePixelShader(device, "ShadowDither_PS.cso", &m_pDitherPixelShader));
    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(DitherConstants), m_pDitherConstantBufferData));

    D3D11_SAMPLER_DESC ditherSamplerDesc = {};
    ditherSamplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    ditherSamplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    ditherSamplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
    ditherSamplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ditherSamplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ditherSamplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
    ThrowIfFailed(device->CreateSamplerState(&ditherSamplerDesc, m_ditherSamplerState.GetAddressOf()));


    D3D11_SAMPLER_DESC samplerDesc = {};
    samplerDesc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_MIRROR;
    samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_MIRROR;
    samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_MIRROR;
    samplerDesc.ComparisonFunc = D3D11_COMPARISON_GREATER_EQUAL;
    samplerDesc.MinLOD = 0;
    samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;

    ThrowIfFailed(device->CreateSamplerState(&samplerDesc, m_comparisonSamplerState.GetAddressOf()));

    D3D11_RASTERIZER_DESC shadowRS = {};
    shadowRS.FillMode = D3D11_FILL_SOLID;
    shadowRS.CullMode = D3D11_CULL_BACK; // use FRONT if you have light-leak issues
    shadowRS.FrontCounterClockwise = FALSE;

    shadowRS.DepthBias = -1000;              // NEGATED for reverse-Z
    shadowRS.SlopeScaledDepthBias = -2.0f;   // NEGATED for reverse-Z
    shadowRS.DepthBiasClamp = -1.0f;         // NEGATED for reverse-Z

    shadowRS.DepthClipEnable = TRUE;
    shadowRS.ScissorEnable = FALSE;
    shadowRS.MultisampleEnable = FALSE;
    shadowRS.AntialiasedLineEnable = FALSE;

    ThrowIfFailed(device->CreateRasterizerState(&shadowRS, m_shadowRasterizer.GetAddressOf()));

    // Point and spot lights sit inside rooms made of single sided walls, so both sides cast shadows
    shadowRS.CullMode = D3D11_CULL_NONE;
    ThrowIfFailed(device->CreateRasterizerState(&shadowRS, m_localShadowRasterizer.GetAddressOf()));

    // Sun cascades: the normal offset in PBR_PS (a couple of texels per cascade) keeps lit surfaces from shadowing
    // themselves. The large depth bias above pushed roofs back far enough that sunlight leaked in where walls meet
    // them, so only a small, clamped slope bias is left. Both sides draw, so single sided walls and roofs block too
    shadowRS.CullMode = D3D11_CULL_NONE;
    shadowRS.DepthBias = 0;
    shadowRS.SlopeScaledDepthBias = -1.0f;   // NEGATED for reverse-Z
    shadowRS.DepthBiasClamp = -0.0001f;      // a couple of centimeters over a cascade's depth range
    m_shadowRasterizer.Reset();
    ThrowIfFailed(device->CreateRasterizerState(&shadowRS, m_shadowRasterizer.GetAddressOf()));

    CreateShadowArray(device, PointShadowMapSize, MaxPointShadows * 6, true, m_pointShadowResourceView, m_pointShadowSliceViews);
    CreateShadowArray(device, SpotShadowMapSize, MaxSpotShadows, false, m_spotShadowResourceView, m_spotShadowSliceViews);


}

void ShadowManager::CreateShadowArray(ID3D11Device* device, uint16_t size, uint32_t slices, bool cube,
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& resourceView, std::vector<Microsoft::WRL::ComPtr<ID3D11DepthStencilView>>& sliceViews)
{
    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = size;
    textureDesc.Height = size;
    textureDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = slices;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(device->CreateTexture2D(&textureDesc, nullptr, texture.GetAddressOf()));

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    if (cube)
    {
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        srvDesc.TextureCubeArray.MipLevels = 1;
        srvDesc.TextureCubeArray.First2DArrayFace = 0;
        srvDesc.TextureCubeArray.NumCubes = slices / 6;
    }
    else
    {
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvDesc.Texture2DArray.MipLevels = 1;
        srvDesc.Texture2DArray.ArraySize = slices;
    }
    ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), &srvDesc, resourceView.GetAddressOf()));

    sliceViews.resize(slices);
    for (uint32_t i = 0; i < slices; i++)
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.FirstArraySlice = i;
        dsvDesc.Texture2DArray.ArraySize = 1;
        ThrowIfFailed(device->CreateDepthStencilView(texture.Get(), &dsvDesc, sliceViews[i].GetAddressOf()));
    }
}

void ShadowManager::DrawShadowDepth(ID3D11DeviceContext* context, const InstanceManager& instanceManager, const std::vector<const Light*>& lights, const BakeArea* bake, bool localShadows)
{
    ProfileFunction

    // The PBR pass reads the shadow maps, they can't stay bound as shader resources while they are depth targets
    ID3D11ShaderResourceView* nullSRVs[16] = { nullptr };
    context->PSSetShaderResources(0, 16, nullSRVs);

    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    Render::SetShaders(m_pPixelShader, m_pVertexShader, m_pInputLayout, context);
    context->PSSetShader(nullptr, nullptr, 0);
    // Dithered materials bind their own sampler, the passes after this one expect the one they had
    Microsoft::WRL::ComPtr<ID3D11SamplerState> previousSampler;
    context->PSGetSamplers(0, 1, previousSampler.GetAddressOf());
    ID3D11SamplerState* ditherSampler = m_ditherSamplerState.Get();
    context->PSSetSamplers(0, 1, &ditherSampler);

    const InstanceList& instances = instanceManager.GetInstances();
    // Terrains cast sun shadows (the cascades and the bake area), drawn after the meshes of each
    m_terrains = &instanceManager.m_terrainsToRender;
    m_instanceManager = &instanceManager;
    // The G-buffer pass uploads them again for its own draws
    m_opaqueParticles = ParticleRenderer::GetOpaque(instanceManager.m_particlesToRender);
    if (!m_opaqueParticles.empty())
    {
        ParticleRenderer::Upload(context, m_opaqueParticles);
    }

    m_hasSunShadow = SceneManager::GetInstance()->GetCurrentScene().GetSun() != nullptr;
    if (!m_hasSunShadow)
    {
        m_cascadeKept.fill(false);
    }
    if (m_hasSunShadow)
    {
        const std::array<Cascade, CascadeCount> previous = m_cascades;
        SetupCascades();
        const Math::Vector3 sun = SceneManager::GetInstance()->GetCurrentScene().GetSun()->Direction.GetNormal();
        const bool sameSun = (sun - m_cascadeSun).LengthSquared() < 1e-10f;
        m_cascadeSun = sun;
        // localShadows is false for RenderView's second camera
        const bool mainView = localShadows;
        m_cascadeFrame++;
        std::array<bool, CascadeCount> draw;
        for (int i = 0; i < CascadeCount; i++)
        {
            draw[i] = true;
            if (mainView && sameSun && i >= FirstAlternatingCascade && m_cascadeKept[i] && (m_cascadeFrame + i) % 2 != 0)
            {
                const Math::Vector3 oldCenter(previous[i].Sphere.x, previous[i].Sphere.y, previous[i].Sphere.z);
                const Math::Vector3 newCenter(m_cascades[i].Sphere.x, m_cascades[i].Sphere.y, m_cascades[i].Sphere.z);
                // Same size (shadow distance, split, field of view) and the camera didn't jump
                if (previous[i].TexelSize == m_cascades[i].TexelSize && (newCenter - oldCenter).Length() < m_cascades[i].Sphere.w * 0.05f)
                {
                    m_cascades[i] = previous[i];
                    draw[i] = false;
                }
            }
            m_cascadeKept[i] = mainView;
        }

        D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(CascadeResolution), static_cast<float>(CascadeResolution), 0.0f, 1.0f };
        context->RSSetViewports(1, &viewport);
        context->RSSetState(m_shadowRasterizer.Get());
        static const char* cascadeNames[] = { "Sun cascade 0", "Sun cascade 1", "Sun cascade 2", "Sun cascade 3", "Sun cascade 4", "Sun cascade 5" };
        for (int i = 0; i < CascadeCount; i++)
        {
            if (!draw[i])
            {
                continue;
            }
            GpuScope(context, cascadeNames[std::min(i, 5)]);
            ID3D11DepthStencilView* depthStencil = m_sunShadowSliceViews[i].Get();
            context->OMSetRenderTargets(0, nullptr, depthStencil);
            context->ClearDepthStencilView(depthStencil, D3D11_CLEAR_DEPTH, 0.0f, 0);
            {
                // Apart from the terrain and grass below
                static const char* meshNames[] = { "Meshes 0", "Meshes 1", "Meshes 2", "Meshes 3", "Meshes 4", "Meshes 5" };
                GpuScope(context, meshNames[std::min(i, 5)]);
                // The far cascades' texels are tens of centimeters: tree impostors cast the same shadow there
                DrawInstances(context, instances, m_cascades[i].ViewProjection, ShadowCull{}, i > 0 ? &m_cascades[i - 1].Sphere : nullptr, i >= 2, i == 1);
                DrawParticleShadows(context, m_cascades[i].ViewProjection);
            }
            // Grass only in the near cascades: blades a few centimeters wide are lost in coarser texels
            constexpr float GrassShadowMaxTexel = 0.12f;
            const float grassTexel = m_cascades[i].TexelSize <= GrassShadowMaxTexel ? m_cascades[i].TexelSize : 0.0f;
            TerrainRenderer::RenderShadows(context, *m_terrains, m_cascades[i].ViewProjection, grassTexel, &m_cascades[i].Sphere, i > 0 ? &m_cascades[i - 1].Sphere : nullptr,
                SceneManager::GetInstance()->GetCurrentScene().GetSun()->Direction.GetNormal());
        }
    }
    m_hasBakeShadow = m_hasSunShadow && bake;
    if (m_hasBakeShadow)
    {
        DrawBakeShadow(context, instances, *bake);
    }

    if (localShadows)
    {
        GpuScope(context, "Point + spot lights");
        DrawLocalShadows(context, instances, lights, bake);
    }

    context->PSSetShader(nullptr, nullptr, 0);
    ID3D11ShaderResourceView* nullSRV = nullptr;
    context->PSSetShaderResources(0, 1, &nullSRV);
    ID3D11SamplerState* sampler = previousSampler.Get();
    context->PSSetSamplers(0, 1, &sampler);
}

void ShadowManager::DrawParticleShadows(ID3D11DeviceContext* context, const Math::Matrix& viewProjection)
{
    bool drawn = false;
    for (ParticleRenderer::Batch* system : m_opaqueParticles)
    {
        if (ParticleRenderer::IsOutsideView(viewProjection, *system))
        {
            continue;
        }
        ParticleRenderer::Draw(context, *RenderManager::GetInstance()->GetDeviceResources(), *system, ParticleRenderer::Pass::Shadow, &viewProjection);
        drawn = true;
    }
    if (drawn)
    {
        // The particle shaders replaced the shadow pass's own
        Render::SetShaders(m_pPixelShader, m_pVertexShader, m_pInputLayout, context);
        context->PSSetShader(nullptr, nullptr, 0);
    }
}

void ShadowManager::DrawBakeShadow(ID3D11DeviceContext* context, const InstanceList& instances, const BakeArea& bake)
{
    Scene& scene = SceneManager::GetInstance()->GetCurrentScene();
    const Math::Vector3 forward = scene.GetSun()->Direction.GetNormal();
    const Math::Vector3 worldUp = fabsf(forward.y) > 0.99f ? Math::Vector3(0, 0, 1) : Math::Vector3(0, 1, 0);
    const Math::Vector3 right = worldUp.Cross(forward).GetNormal();
    const Math::Vector3 up = forward.Cross(right);

    // A sphere around the area. PBR_PS blends into the next cascade over the outer 20% of a sphere, the area stays
    // inside the inner 80%
    const Math::Vector3 center = (bake.BoundsMin + bake.BoundsMax) * 0.5f;
    const float radius = std::max((bake.BoundsMax - bake.BoundsMin).Length() * 0.5f / 0.8f, 1.0f);
    constexpr float CasterDistance = 200.0f;

    using namespace DirectX;
    const Math::Vector3 eye = center - forward * (radius + CasterDistance);
    const XMMATRIX view = XMMatrixLookToLH(Spectral::DxMathUtils::ToDx(eye), Spectral::DxMathUtils::ToDx(forward), Spectral::DxMathUtils::ToDx(up));
    const XMMATRIX projection = XMMatrixOrthographicLH(2.0f * radius, 2.0f * radius, 2.0f * radius + CasterDistance, 0.0f);
    Math::Matrix viewProjection = Spectral::DxMathUtils::ToSp(XMMatrixMultiply(view, projection));
    viewProjection.Transpose();
    m_bakeCascade.ViewProjection = viewProjection;
    m_bakeCascade.Sphere = Math::Vector4(center, radius);
    m_bakeCascade.TexelSize = 2.0f * radius / static_cast<float>(CascadeResolution);

    D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(CascadeResolution), static_cast<float>(CascadeResolution), 0.0f, 1.0f };
    context->RSSetViewports(1, &viewport);
    context->RSSetState(m_shadowRasterizer.Get());
    ID3D11DepthStencilView* depthStencil = m_sunShadowSliceViews[BakeCascadeSlice].Get();
    context->OMSetRenderTargets(0, nullptr, depthStencil);
    context->ClearDepthStencilView(depthStencil, D3D11_CLEAR_DEPTH, 0.0f, 0);
    DrawInstances(context, instances, viewProjection);
    if (m_terrains)
    {
        TerrainRenderer::RenderShadows(context, *m_terrains, viewProjection);
    }
}

void ShadowManager::DrawInstances(ID3D11DeviceContext* context, const InstanceList& instances, const Math::Matrix& viewProjection, const ShadowCull& cull, const Math::Vector4* coveredBy, bool impostors, bool farProxies)
{
    // The previous cascade's sharp part: the view uses it alone inside 80% of its sphere (it blends over the rest)
    Math::Vector3 sunDirection(0.0f, -1.0f, 0.0f);
    if (coveredBy)
    {
        if (const Light* sun = SceneManager::GetInstance()->GetCurrentScene().GetSun())
        {
            sunDirection = sun->Direction.GetNormal();
        }
    }
    const auto coveredBox = [&](const Math::Vector3& boundsMin, const Math::Vector3& boundsMax)
    {
        if (!coveredBy || boundsMin.x == -FLT_MAX || boundsMax.x == FLT_MAX)
        {
            return false;
        }
        // The box and where its shadow falls: swept along the sun until it is a box height below
        const float height = boundsMax.y - boundsMin.y;
        const Math::Vector3 sweep = sunDirection * (height / std::max(std::fabs(sunDirection.y), 0.15f));
        const Math::Vector3 low(std::min(boundsMin.x, boundsMin.x + sweep.x), std::min(boundsMin.y, boundsMin.y + sweep.y), std::min(boundsMin.z, boundsMin.z + sweep.z));
        const Math::Vector3 high(std::max(boundsMax.x, boundsMax.x + sweep.x), std::max(boundsMax.y, boundsMax.y + sweep.y), std::max(boundsMax.z, boundsMax.z + sweep.z));
        // Its farthest corner from the sphere's center
        const Math::Vector3 center(coveredBy->x, coveredBy->y, coveredBy->z);
        const float dx = std::max(std::fabs(low.x - center.x), std::fabs(high.x - center.x));
        const float dy = std::max(std::fabs(low.y - center.y), std::fabs(high.y - center.y));
        const float dz = std::max(std::fabs(low.z - center.z), std::fabs(high.z - center.z));
        const float inner = coveredBy->w * 0.78f;
        return dx * dx + dy * dy + dz * dz < inner * inner;
    };
    const auto covered = [&](const InstanceManager::InstanceData& data)
    {
        return coveredBox(data.BoundsMin, data.BoundsMax);
    };
    struct
    {
        Math::Matrix ViewProjection;
        Math::Vector4 Position;
    } camera{ viewProjection, cull.Radius < FLT_MAX ? Math::Vector4(cull.Center.x, cull.Center.y, cull.Center.z, 1.0f) : Math::Vector4(Render::GetCameraPosition().x, Render::GetCameraPosition().y, Render::GetCameraPosition().z, 0.0f) };
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, m_pVertexConstantBufferData, &camera, context);

    UINT stride = sizeof(Mesh::Vertex);
    UINT offset = 0;
    UINT strideInstance = sizeof(Math::Matrix);

    const float center[3] = { cull.Center.x, cull.Center.y, cull.Center.z };
    // The view's four side planes (rows of the transposed view projection, w +- x / y). Batches outside them cast
    // nothing into this map. Near and far stay open: casters between the light and the view still count
    float planes[4][4];
    for (int plane = 0; plane < 4; plane++)
    {
        const int axis = plane / 2;
        const float sign = plane % 2 == 0 ? 1.0f : -1.0f;
        for (int i = 0; i < 4; i++)
        {
            planes[plane][i] = viewProjection.data[3][i] + sign * viewProjection.data[axis][i];
        }
        // Normalized, so a sphere's distance can be compared with its radius
        const float length = std::sqrt(planes[plane][0] * planes[plane][0] + planes[plane][1] * planes[plane][1] + planes[plane][2] * planes[plane][2]);
        if (length > 0.0f)
        {
            for (int i = 0; i < 4; i++)
            {
                planes[plane][i] /= length;
            }
        }
    }
    // One instance's bounding sphere: the same tests as a batch's box
    const auto rejectInstance = [&](const Math::Vector3& sphereCenter, float radius)
    {
        for (const float* plane : planes)
        {
            if (plane[0] * sphereCenter.x + plane[1] * sphereCenter.y + plane[2] * sphereCenter.z + plane[3] < -radius)
            {
                return true;
            }
        }
        const Math::Vector3 extent(radius, radius, radius);
        if (coveredBox(sphereCenter - extent, sphereCenter + extent))
        {
            return true;
        }
        if (cull.Radius < FLT_MAX)
        {
            const float reach = cull.Radius + radius;
            if ((sphereCenter - cull.Center).LengthSquared() > reach * reach)
            {
                return true;
            }
            const float c[3] = { sphereCenter.x, sphereCenter.y, sphereCenter.z };
            if (cull.Axis >= 0 && (cull.Sign > 0.0f ? c[cull.Axis] + radius < center[cull.Axis] : c[cull.Axis] - radius > center[cull.Axis]))
            {
                return true;
            }
        }
        return false;
    };
    const auto outsideView = [&planes](const InstanceManager::InstanceData& data)
    {
        if (data.BoundsMin.x == -FLT_MAX || data.BoundsMax.x == FLT_MAX)
        {
            return false;
        }
        for (const float* plane : planes)
        {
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
    int culled = 0;
    // Materials whose shader also draws the shadow (wind, alpha cut) are bound once for their run of batches (the
    // list is sorted by material)
    DefaultMaterial* shadowMaterial = nullptr;
    DefaultMaterial::Batch shadowBatch;
    const auto endShadowBatch = [&]()
    {
        if (shadowMaterial)
        {
            shadowMaterial->EndShadowBatch(context, shadowBatch);
            shadowMaterial = nullptr;
            // Its stages replaced the shadow pass's own, put them back
            Render::SetShaders(m_pPixelShader, m_pVertexShader, m_pInputLayout, context);
            context->PSSetShader(nullptr, nullptr, 0);
            Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, m_pVertexConstantBufferData, &camera, context);
        }
    };
    for (const auto& [instance, matrixes] : instances)
    {
        if (!instance.IsMesh() || matrixes.CurrentInstanceCount == 0 || !matrixes.CastShadows)
        {
            continue;
        }
        if (outsideView(matrixes) || covered(matrixes))
        {
            culled++;
            continue;
        }
        // Generated trees cast their shadow with the next LOD's geometry, or in maps that need no detail with their
        // impostor (once per tree: the LOD's other meshes are skipped)
        const Mesh& source = *instance.GetMesh();
        if (impostors && source.SkipInImpostorShadows)
        {
            continue;
        }
        const bool useImpostor = impostors && source.ShadowImpostor && source.ShadowImpostorMaterial;
        const std::shared_ptr<Mesh>& proxy = farProxies && source.ShadowProxyFar ? source.ShadowProxyFar : source.ShadowProxy;
        const std::shared_ptr<Mesh> mesh = useImpostor ? source.ShadowImpostor : (proxy ? proxy : instance.GetMesh());

        if (cull.Radius < FLT_MAX)
        {
            const float boundsMin[3] = { matrixes.BoundsMin.x, matrixes.BoundsMin.y, matrixes.BoundsMin.z };
            const float boundsMax[3] = { matrixes.BoundsMax.x, matrixes.BoundsMax.y, matrixes.BoundsMax.z };
            // Closest point of the box to the light
            float distanceSquared = 0.0f;
            for (int axis = 0; axis < 3; axis++)
            {
                const float closest = std::clamp(center[axis], boundsMin[axis], boundsMax[axis]);
                distanceSquared += (center[axis] - closest) * (center[axis] - closest);
            }
            if (distanceSquared > cull.Radius * cull.Radius)
            {
                continue;
            }
            // A cube face only sees the half space in front of the light along its axis
            if (cull.Axis >= 0 && (cull.Sign > 0.0f ? boundsMax[cull.Axis] < center[cull.Axis] : boundsMin[cull.Axis] > center[cull.Axis]))
            {
                continue;
            }
        }

        // Dithered alpha: the same pattern as the G-buffer, so the filtered shadow follows the alpha
        auto* material = useImpostor ? source.ShadowImpostorMaterial.get() : dynamic_cast<DefaultMaterial*>(instance.Material.get());
        // Additive surfaces are light, they cast no shadow. Transparent ones a dithered shadow as dense as their alpha
        if (material && material->GetBlendMode() == DefaultMaterial::Additive)
        {
            continue;
        }
        // A batch reaches across the level (every copy of a mesh, 32 m tree buckets), its instances outside this map
        // are dropped one by one
        InstanceManager::InstanceData culledData;
        const auto cullResult = m_instanceManager ? m_instanceManager->CullInstances(context, source, matrixes, culledData, rejectInstance) : InstanceManager::CullResult::All;
        if (cullResult == InstanceManager::CullResult::None)
        {
            culled++;
            continue;
        }
        const InstanceManager::InstanceData& drawn = cullResult == InstanceManager::CullResult::Some ? culledData : matrixes;
        // Project shaders with a vertex stage (wind, vertex animation) draw with their own stages, so the shadow moves
        // with the mesh and alpha cut outs (leaves) cast the right shape
        if (material && material->UsesShaderInShadows())
        {
            if (material != shadowMaterial)
            {
                endShadowBatch();
                material->BeginShadowBatch(context, shadowBatch, mesh.get());
                shadowMaterial = material;
            }
            material->DrawInBatch(context, shadowBatch, *mesh, drawn, drawn.FirstInstance, drawn.CurrentInstanceCount);
            continue;
        }
        endShadowBatch();
        const bool dithered = material && (material->GetMaterialSettings().DitheredAlpha || material->GetBlendMode() == DefaultMaterial::Transparent);
        if (dithered)
        {
            const auto& settings = material->GetMaterialSettings();
            const auto albedo = material->GetTexture(DefaultMaterial::BaseColor);
            ID3D11ShaderResourceView* albedoView = albedo ? albedo->GetResourceView().Get() : nullptr;
            DitherConstants constants = {};
            constants.Color = settings.Color;
            constants.TexelDensity = settings.TexelDensity;
            constants.WorldSpaceUV = settings.WorldSpaceUV ? 1.0f : 0.0f;
            constants.UVOffset = settings.UVOffset;
            constants.HasAlbedo = albedoView ? 1.0f : 0.0f;
            Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 1, m_pDitherConstantBufferData, &constants, context);
            context->PSSetShaderResources(0, 1, &albedoView);
            context->PSSetShader(m_pDitherPixelShader.Get(), nullptr, 0);
        }

        context->IASetVertexBuffers(0, 1, mesh->m_pVertexBuffer.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(mesh->m_pIndexBuffer.Get(), DXGI_FORMAT_R32_UINT, 0);
        context->IASetVertexBuffers(1, 1, drawn.Buffer.GetAddressOf(), &strideInstance, &offset);
        context->DrawIndexedInstanced(static_cast<UINT>(mesh->indices32.size()), drawn.CurrentInstanceCount, 0, 0, drawn.FirstInstance);
        GpuProfiler::CountDraw(drawn.CurrentInstanceCount, mesh->indices32.size() / 3);

        if (dithered)
        {
            context->PSSetShader(nullptr, nullptr, 0);
        }
    }
    endShadowBatch();
    (void)culled;
}

namespace
{
    // Reverse-Z like the main camera, far and near are swapped
    Math::Matrix MakeShadowViewProjection(const Math::Vector3& position, const Math::Vector3& direction, const Math::Vector3& up, float fovRadians, float nearClip, float farClip)
    {
        using namespace DirectX;
        const XMMATRIX view = XMMatrixLookToLH(Spectral::DxMathUtils::ToDx(position), Spectral::DxMathUtils::ToDx(direction), Spectral::DxMathUtils::ToDx(up));
        const XMMATRIX projection = XMMatrixPerspectiveFovLH(fovRadians, 1.0f, farClip, nearClip);
        Math::Matrix viewProjection = Spectral::DxMathUtils::ToSp(XMMatrixMultiply(view, projection));
        viewProjection.Transpose();
        return viewProjection;
    }

    constexpr float ShadowNearClip = 0.05f;
}

void ShadowManager::DrawLocalShadows(ID3D11DeviceContext* context, const InstanceList& instances, const std::vector<const Light*>& lights, const BakeArea* bake)
{
    m_localShadows.clear();
    m_frame++;

    // Shadow slots are limited, the lights closest to the camera get them. While probes are captured the lights
    // closest to those probes do, a lamp without a shadow lights the rooms behind its walls too
    const Math::Vector3 cameraPosition = Render::GetCameraPosition();
    // A frame's probes can cover a long strip of the level, the lights inside it go by the distance to its center
    const auto distanceSquared = [&](const Light* light)
    {
        if (!bake)
        {
            return std::make_pair(0.0f, (light->Position - cameraPosition).LengthSquared());
        }
        const Math::Vector3 closest(
            std::clamp(light->Position.x, bake->FocusMin.x, bake->FocusMax.x),
            std::clamp(light->Position.y, bake->FocusMin.y, bake->FocusMax.y),
            std::clamp(light->Position.z, bake->FocusMin.z, bake->FocusMax.z));
        return std::make_pair((light->Position - closest).LengthSquared(), (light->Position - (bake->FocusMin + bake->FocusMax) * 0.5f).LengthSquared());
    };
    std::vector<const Light*> pointLights;
    std::vector<const Light*> spotLights;
    for (const Light* light : lights)
    {
        if (light->CastShadows && light->Attenuation > 0.0f)
        {
            if (light->Type == Light::LightType::Point)
            {
                pointLights.push_back(light);
            }
            else if (light->Type == Light::LightType::Spot && light->Direction.LengthSquared() > 0.0001f)
            {
                spotLights.push_back(light);
            }
        }
    }
    const auto byDistance = [&](const Light* a, const Light* b)
    {
        return distanceSquared(a) < distanceSquared(b);
    };
    std::stable_sort(pointLights.begin(), pointLights.end(), byDistance);
    std::stable_sort(spotLights.begin(), spotLights.end(), byDistance);
    if (pointLights.size() > MaxPointShadows)
    {
        pointLights.resize(MaxPointShadows);
    }
    if (spotLights.size() > MaxSpotShadows)
    {
        spotLights.resize(MaxSpotShadows);
    }

    context->RSSetState(m_localShadowRasterizer.Get());

    // Point lights. Slots of lights that dropped out are freed, new lights take a free slot and are drawn right away
    for (PointShadowSlot& slot : m_pointSlots)
    {
        if (slot.SourceLight && std::find(pointLights.begin(), pointLights.end(), slot.SourceLight) == pointLights.end())
        {
            slot = PointShadowSlot{};
        }
    }
    for (const Light* light : pointLights)
    {
        const auto owned = std::find_if(m_pointSlots.begin(), m_pointSlots.end(), [&](const PointShadowSlot& slot) { return slot.SourceLight == light; });
        if (owned == m_pointSlots.end())
        {
            const auto free = std::find_if(m_pointSlots.begin(), m_pointSlots.end(), [](const PointShadowSlot& slot) { return slot.SourceLight == nullptr; });
            free->SourceLight = light;
            free->LastUpdate = 0;
        }
    }

    // Moved, resized or new lights must be redrawn now, their old map would put shadows in the wrong place.
    // The rest take turns, the longest waiting first
    std::vector<int> mustUpdate;
    std::vector<int> mayUpdate;
    for (int i = 0; i < MaxPointShadows; i++)
    {
        const PointShadowSlot& slot = m_pointSlots[i];
        if (!slot.SourceLight)
        {
            continue;
        }
        const bool moved = (slot.SourceLight->Position - slot.Position).LengthSquared() > 0.0001f;
        if (slot.LastUpdate == 0 || moved || fabsf(std::min(slot.SourceLight->GetRange(), MaxLocalShadowDistance) - slot.FarClip) > 0.01f)
        {
            mustUpdate.push_back(i);
        }
        else
        {
            mayUpdate.push_back(i);
        }
    }
    // A light whose whole range is off screen can't light anything visible: its map waits (probe captures look
    // everywhere, they don't skip)
    if (!bake)
    {
        const Math::Matrix viewProjection = Render::GetViewProjectionMatrix();
        float planes[4][4];
        for (int plane = 0; plane < 4; plane++)
        {
            for (int i = 0; i < 4; i++)
            {
                planes[plane][i] = viewProjection.data[3][i] + (plane % 2 == 0 ? 1.0f : -1.0f) * viewProjection.data[plane / 2][i];
            }
        }
        const auto offScreen = [&planes](const Light* light)
        {
            const float radius = light->GetRange();
            for (const float* plane : planes)
            {
                const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
                if (length > 1e-6f && (plane[0] * light->Position.x + plane[1] * light->Position.y + plane[2] * light->Position.z + plane[3]) / length < -radius)
                {
                    return true;
                }
            }
            return false;
        };
        const auto drop = [&](std::vector<int>& list)
        {
            list.erase(std::remove_if(list.begin(), list.end(), [&](int slot) { return offScreen(m_pointSlots[slot].SourceLight); }), list.end());
        };
        drop(mustUpdate);
        drop(mayUpdate);
    }
    std::sort(mayUpdate.begin(), mayUpdate.end(), [&](int a, int b) { return m_pointSlots[a].LastUpdate < m_pointSlots[b].LastUpdate; });
    // At most PointShadowUpdatesPerFrame maps a frame (6 faces each): new and moved lights first, nearest first,
    // then the longest waiting. A new light has no shadow until its turn, which is a frame or two. Probe captures
    // need every map now
    if (!bake && static_cast<int>(mustUpdate.size()) > PointShadowUpdatesPerFrame)
    {
        std::sort(mustUpdate.begin(), mustUpdate.end(), [&](int a, int b)
        {
            return (m_pointSlots[a].SourceLight->Position - cameraPosition).LengthSquared() < (m_pointSlots[b].SourceLight->Position - cameraPosition).LengthSquared();
        });
        mustUpdate.resize(PointShadowUpdatesPerFrame);
    }
    const int turns = std::max(PointShadowUpdatesPerFrame - static_cast<int>(mustUpdate.size()), 0);
    for (int i = 0; i < turns && i < static_cast<int>(mayUpdate.size()); i++)
    {
        mustUpdate.push_back(mayUpdate[i]);
    }

    if (!mustUpdate.empty())
    {
        D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(PointShadowMapSize), static_cast<float>(PointShadowMapSize), 0.0f, 1.0f };
        context->RSSetViewports(1, &viewport);
    }
    // Face order and up vectors of a D3D cube map: +X, -X, +Y, -Y, +Z, -Z
    const Math::Vector3 directions[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
    const Math::Vector3 ups[6] = { {0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0} };
    for (int slotIndex : mustUpdate)
    {
        PointShadowSlot& slot = m_pointSlots[slotIndex];
        slot.Position = slot.SourceLight->Position;
        slot.FarClip = std::min(slot.SourceLight->GetRange(), MaxLocalShadowDistance);
        slot.LastUpdate = m_frame;
        for (int face = 0; face < 6; face++)
        {
            ID3D11DepthStencilView* depthStencil = m_pointShadowSliceViews[slotIndex * 6 + face].Get();
            context->OMSetRenderTargets(0, nullptr, depthStencil);
            context->ClearDepthStencilView(depthStencil, D3D11_CLEAR_DEPTH, 0.0f, 0);
            const ShadowCull cull{ slot.Position, slot.FarClip, face / 2, face % 2 == 0 ? 1.0f : -1.0f };
            const Math::Matrix faceViewProjection = MakeShadowViewProjection(slot.Position, directions[face], ups[face], Math::HalfPI, ShadowNearClip, slot.FarClip);
            DrawInstances(context, instances, faceViewProjection, cull, nullptr, true);
            DrawParticleShadows(context, faceViewProjection);
        }
    }
    for (int i = 0; i < MaxPointShadows; i++)
    {
        const PointShadowSlot& slot = m_pointSlots[i];
        if (slot.SourceLight && slot.LastUpdate != 0)
        {
            LocalShadow shadow;
            shadow.SourceLight = slot.SourceLight;
            shadow.Slot = i;
            shadow.NearClip = ShadowNearClip;
            shadow.FarClip = slot.FarClip;
            shadow.TexelScale = 2.0f / static_cast<float>(PointShadowMapSize);
            m_localShadows.push_back(shadow);
        }
    }

    // Spot lights are one pass each, they are all redrawn every frame
    if (!spotLights.empty())
    {
        D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(SpotShadowMapSize), static_cast<float>(SpotShadowMapSize), 0.0f, 1.0f };
        context->RSSetViewports(1, &viewport);
    }
    for (int i = 0; i < static_cast<int>(spotLights.size()); i++)
    {
        const Light* light = spotLights[i];
        LocalShadow shadow;
        shadow.SourceLight = light;
        shadow.Slot = i;
        shadow.NearClip = ShadowNearClip;
        shadow.FarClip = std::min(light->GetRange(), MaxLocalShadowDistance);
        const float halfFov = Math::ConvertToRadians(std::clamp(light->OuterConeAngle, 1.0f, 89.0f));
        shadow.TexelScale = 2.0f * tanf(halfFov) / static_cast<float>(SpotShadowMapSize);

        // Any up vector that is not parallel to the light direction works
        const Math::Vector3 direction = light->Direction.GetNormal();
        const Math::Vector3 up = fabsf(direction.y) > 0.99f ? Math::Vector3(0, 0, 1) : Math::Vector3(0, 1, 0);
        shadow.ViewProjection = MakeShadowViewProjection(light->Position, direction, up, halfFov * 2.0f, shadow.NearClip, shadow.FarClip);

        ID3D11DepthStencilView* depthStencil = m_spotShadowSliceViews[i].Get();
        context->OMSetRenderTargets(0, nullptr, depthStencil);
        context->ClearDepthStencilView(depthStencil, D3D11_CLEAR_DEPTH, 0.0f, 0);
        DrawInstances(context, instances, shadow.ViewProjection, ShadowCull{ light->Position, shadow.FarClip }, nullptr, true);
        DrawParticleShadows(context, shadow.ViewProjection);
        m_localShadows.push_back(shadow);
    }
}

const ShadowManager::LocalShadow* ShadowManager::FindLocalShadow(const Light* light) const
{
    for (const LocalShadow& shadow : m_localShadows)
    {
        if (shadow.SourceLight == light)
        {
            return &shadow;
        }
    }
    return nullptr;
}


void ShadowManager::SetupCascades()
{
    Scene& scene = SceneManager::GetInstance()->GetCurrentScene();
    const auto& settings = scene.GetLightingSettings();
    const PerspectiveCamera* camera = RenderManager::GetInstance()->GetCamera();
    Math::Matrix cameraWorld = const_cast<PerspectiveCamera*>(camera)->GetWorldMatrix();

    // Light space basis. Its rotation only depends on the sun, so moving the camera only moves the cascades
    const Math::Vector3 forward = scene.GetSun()->Direction.GetNormal();
    const Math::Vector3 worldUp = fabsf(forward.y) > 0.99f ? Math::Vector3(0, 0, 1) : Math::Vector3(0, 1, 0);
    const Math::Vector3 right = worldUp.Cross(forward).GetNormal();
    const Math::Vector3 up = forward.Cross(right);

    // Split distances: a blend of logarithmic (even detail on screen) and linear (even size) spacing
    const float nearClip = camera->m_nearClip;
    const float shadowDistance = std::max(settings.ShadowDistance, nearClip + 1.0f);
    const float lambda = std::clamp(settings.ShadowCascadeSplit, 0.0f, 1.0f);
    float splits[CascadeCount + 1];
    splits[0] = nearClip;
    for (int i = 1; i <= CascadeCount; i++)
    {
        const float fraction = static_cast<float>(i) / CascadeCount;
        const float logarithmic = nearClip * std::pow(shadowDistance / nearClip, fraction);
        const float linear = nearClip + (shadowDistance - nearClip) * fraction;
        splits[i] = lambda * logarithmic + (1.0f - lambda) * linear;
    }

    const float tanY = tanf(camera->m_fov * 0.5f);
    const float tanX = tanY * camera->m_aspectRatio;
    // How far behind a cascade casters can be, a mountain or a tall building outside it can still shade it
    constexpr float CasterDistance = 200.0f;

    for (int i = 0; i < CascadeCount; i++)
    {
        // Bounding sphere of the slice of the view. A sphere keeps the same size however the camera turns,
        // a tight box changes size every frame and every texel's footprint with it.
        // The center on the view axis, with the radius reaching the far corners. Its distance from the camera depends
        // only on the split and the field of view, so the sphere doesn't change when the camera turns
        const float nearDepth = splits[i];
        const float farDepth = splits[i + 1];
        const float farCornerSquared = (tanX * tanX + tanY * tanY) * farDepth * farDepth;
        const float nearCornerSquared = (tanX * tanX + tanY * tanY) * nearDepth * nearDepth;
        float centerDepth = 0.5f * (nearDepth + farDepth) + 0.5f * (farCornerSquared - nearCornerSquared) / (farDepth - nearDepth);
        centerDepth = std::clamp(centerDepth, nearDepth, farDepth);
        const float radiusSquared = std::max(farCornerSquared + (farDepth - centerDepth) * (farDepth - centerDepth),
            nearCornerSquared + (centerDepth - nearDepth) * (centerDepth - nearDepth));
        // Rounded up so float noise doesn't change the texel size from frame to frame
        const float radius = std::ceil(std::sqrt(radiusSquared) * 16.0f) / 16.0f;
        // Matrix * Vector3 only rotates, the camera position is added
        Math::Vector3 center = cameraWorld * Math::Vector3(0.0f, 0.0f, centerDepth) + cameraWorld.GetPosition();

        // Moving in whole texels: a shadow edge then always lands on the same texels and doesn't shimmer
        const float texelSize = 2.0f * radius / static_cast<float>(CascadeResolution);
        const float x = std::floor(center.Dot(right) / texelSize) * texelSize;
        const float y = std::floor(center.Dot(up) / texelSize) * texelSize;
        const float z = center.Dot(forward);
        center = right * x + up * y + forward * z;

        // Reverse-Z like every other shadow map, far and near are swapped
        using namespace DirectX;
        const Math::Vector3 eye = center - forward * (radius + CasterDistance);
        const XMMATRIX view = XMMatrixLookToLH(Spectral::DxMathUtils::ToDx(eye), Spectral::DxMathUtils::ToDx(forward), Spectral::DxMathUtils::ToDx(up));
        const XMMATRIX projection = XMMatrixOrthographicLH(2.0f * radius, 2.0f * radius, 2.0f * radius + CasterDistance, 0.0f);
        Math::Matrix viewProjection = Spectral::DxMathUtils::ToSp(XMMatrixMultiply(view, projection));
        viewProjection.Transpose();

        m_cascades[i].ViewProjection = viewProjection;
        m_cascades[i].Sphere = Math::Vector4(center, radius);
        m_cascades[i].TexelSize = texelSize;
    }
}
