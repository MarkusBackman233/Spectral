#include "ReflectionProbeManager.h"
#include "iRender.h"
#include "ProfilerManager.h"
#include <algorithm>

namespace
{
    // A cube map array with a render target per face (and mip), so the filter can draw into one face of one probe
    void CreateCubeArray(ID3D11Device* device, unsigned int size, unsigned int mips, int cubes,
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv, std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>>& rtvs)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = size;
        desc.Height = size;
        desc.MipLevels = mips;
        desc.ArraySize = 6 * cubes;
        desc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = desc.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        srvDesc.TextureCubeArray.MipLevels = mips;
        srvDesc.TextureCubeArray.NumCubes = cubes;
        ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), &srvDesc, srv.GetAddressOf()));

        rtvs.resize(static_cast<size_t>(6 * cubes) * mips);
        for (int slice = 0; slice < 6 * cubes; slice++)
        {
            for (unsigned int mip = 0; mip < mips; mip++)
            {
                D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
                rtvDesc.Format = desc.Format;
                rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
                rtvDesc.Texture2DArray.MipSlice = mip;
                rtvDesc.Texture2DArray.FirstArraySlice = slice;
                rtvDesc.Texture2DArray.ArraySize = 1;
                ThrowIfFailed(device->CreateRenderTargetView(texture.Get(), &rtvDesc, rtvs[slice * mips + mip].GetAddressOf()));
            }
        }

        // Black until a probe is baked into it
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(context.GetAddressOf());
        const float black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        for (auto& rtv : rtvs)
        {
            context->ClearRenderTargetView(rtv.Get(), black);
        }
    }
}

float ReflectionProbe::GetVolume() const
{
    return InfluenceShape == Shape::Sphere ? 4.18879f * Radius * Radius * Radius : Extents.x * Extents.y * Extents.z * 8.0f;
}

void ReflectionProbeManager::CreateResources(ID3D11Device* device)
{
    ThrowIfFailed(Render::CreatePixelShader(device, "ProbeFilter_PS.cso", &m_pixelShader));
    ThrowIfFailed(Render::CreateConstantBuffer(device, sizeof(FilterConstantBuffer), m_filterConstantBuffer));
    PostProcessing::CreatePostProcessingResources(device);

    // The capture has mips so the filter can read blurred versions of it
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = CaptureSize;
    desc.Height = CaptureSize;
    desc.MipLevels = SpecularMips;
    desc.ArraySize = 6;
    desc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, m_captureTexture.GetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(m_captureTexture.Get(), nullptr, m_captureSRV.GetAddressOf()));

    CreateCubeArray(device, IrradianceSize, 1, MaxProbes, m_irradianceSRV, m_irradianceRTVs);
    CreateCubeArray(device, CaptureSize, SpecularMips, MaxProbes, m_specularSRV, m_specularRTVs);
}

void ReflectionProbeManager::SubmitProbe(ReflectionProbe* probe)
{
    m_submitted.push_back(probe);
}

ReflectionProbeManager::CaptureJob ReflectionProbeManager::Update(bool allowCapture)
{
    m_frameProbes.assign(m_submitted.begin(), m_submitted.end());

    // Slots of probes that are gone (deleted, deactivated, scene changed) are freed
    for (Slot& slot : m_slots)
    {
        if (slot.Probe && std::find(m_frameProbes.begin(), m_frameProbes.end(), slot.Probe) == m_frameProbes.end())
        {
            slot = Slot{};
        }
    }

    bool bakeAll = m_bakeAllRequested;
    m_bakeAllRequested = false;
    for (ReflectionProbe* probe : m_submitted)
    {
        bakeAll |= probe->BakeRequested;
        probe->BakeRequested = false;
    }

    for (const ReflectionProbe* probe : m_frameProbes)
    {
        auto slot = std::find_if(m_slots.begin(), m_slots.end(), [&](const Slot& s) { return s.Probe == probe; });
        if (slot == m_slots.end())
        {
            slot = std::find_if(m_slots.begin(), m_slots.end(), [](const Slot& s) { return s.Probe == nullptr; });
            if (slot == m_slots.end())
            {
                continue; // More probes than slots, the extra ones do nothing
            }
            *slot = Slot{};
            slot->Probe = probe;
            slot->LastPosition = probe->Position;
        }

        if ((probe->Position - slot->LastPosition).LengthSquared() > 0.000001f)
        {
            slot->StableFrames = 0;
        }
        else
        {
            slot->StableFrames++;
        }
        slot->LastPosition = probe->Position;

        // Moved since its bake: capture it again from the new place, starting over with the first bounce
        if (slot->Baked && (probe->Position - slot->BakedPosition).LengthSquared() > 0.000001f)
        {
            slot->NextBounce = 0;
        }
    }
    if (bakeAll)
    {
        for (Slot& slot : m_slots)
        {
            slot.NextBounce = 0;
        }
    }
    m_submitted.clear();
    if (!allowCapture)
    {
        return CaptureJob{};
    }

    // All first bounces before any second one, so the second bounce sees every room's light
    for (int bounce = 0; bounce < Bounces; bounce++)
    {
        for (int i = 0; i < MaxProbes; i++)
        {
            const Slot& slot = m_slots[i];
            if (slot.Probe && slot.NextBounce == bounce && slot.StableFrames >= 10)
            {
                return CaptureJob{ slot.Probe, i, bounce };
            }
        }
        // A probe still waiting for its first bounce holds back the second bounces
        const bool waiting = std::any_of(m_slots.begin(), m_slots.end(), [&](const Slot& s) { return s.Probe && s.NextBounce == bounce; });
        if (waiting)
        {
            break;
        }
    }
    return CaptureJob{};
}

void ReflectionProbeManager::CopyCaptureFace(ID3D11DeviceContext* context, ID3D11RenderTargetView* litImage, int face)
{
    Microsoft::WRL::ComPtr<ID3D11Resource> source;
    litImage->GetResource(source.GetAddressOf());
    const D3D11_BOX box{ 0, 0, 0, CaptureSize, CaptureSize, 1 };
    context->CopySubresourceRegion(m_captureTexture.Get(), D3D11CalcSubresource(0, face, SpecularMips), 0, 0, 0, source.Get(), 0, &box);
}

void ReflectionProbeManager::FinishCapture(ID3D11DeviceContext* context, const CaptureJob& job)
{
    ProfileFunction
    context->GenerateMips(m_captureSRV.Get());

    // PBR_PS has the maps bound while lighting, they can't be render targets at the same time
    ID3D11ShaderResourceView* nullSRVs[16] = {};
    context->PSSetShaderResources(0, 16, nullSRVs);

    SetVertexBuffer(context);
    Render::SetShaders(m_pixelShader, m_vertexShader, m_inputLayout, context);
    context->PSSetShaderResources(0, 1, m_captureSRV.GetAddressOf());

    const auto draw = [&](ID3D11RenderTargetView* target, unsigned int size, int face, float mode, float roughness)
    {
        D3D11_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(size), static_cast<float>(size), 0.0f, 1.0f };
        context->RSSetViewports(1, &viewport);
        context->OMSetRenderTargets(1, &target, nullptr);
        FilterConstantBuffer constants{ Math::Vector4(static_cast<float>(face), mode, roughness, static_cast<float>(CaptureSize)) };
        Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 0, m_filterConstantBuffer, &constants, context);
        context->Draw(4, 0);
    };

    for (int face = 0; face < 6; face++)
    {
        draw(m_irradianceRTVs[job.Slot * 6 + face].Get(), IrradianceSize, face, 0.0f, 0.0f);
        for (unsigned int mip = 0; mip < SpecularMips; mip++)
        {
            const float roughness = static_cast<float>(mip) / static_cast<float>(SpecularMips - 1);
            draw(m_specularRTVs[(job.Slot * 6 + face) * SpecularMips + mip].Get(), CaptureSize >> mip, face, 1.0f, roughness);
        }
    }

    ID3D11ShaderResourceView* nullSRV = nullptr;
    context->PSSetShaderResources(0, 1, &nullSRV);
    ID3D11RenderTargetView* nullRTV = nullptr;
    context->OMSetRenderTargets(1, &nullRTV, nullptr);

    Slot& slot = m_slots[job.Slot];
    if (slot.Probe == job.Probe)
    {
        slot.Baked = true;
        slot.BakedPosition = job.Probe->Position;
        slot.NextBounce = job.Bounce + 1;
    }
}

int ReflectionProbeManager::GetShaderProbes(ShaderProbe* probes, int maxCount) const
{
    std::vector<int> baked;
    for (int i = 0; i < MaxProbes; i++)
    {
        if (m_slots[i].Probe && m_slots[i].Baked)
        {
            baked.push_back(i);
        }
    }
    std::sort(baked.begin(), baked.end(), [&](int a, int b)
        {
            const ReflectionProbe* pa = m_slots[a].Probe;
            const ReflectionProbe* pb = m_slots[b].Probe;
            if (pa->Priority != pb->Priority)
            {
                return pa->Priority > pb->Priority;
            }
            return pa->GetVolume() < pb->GetVolume();
        });

    int count = 0;
    for (int index : baked)
    {
        if (count >= maxCount)
        {
            break;
        }
        const ReflectionProbe* probe = m_slots[index].Probe;
        const bool sphere = probe->InfluenceShape == ReflectionProbe::Shape::Sphere;
        probes[count].Center = Math::Vector4(probe->Position + probe->BoxOffset, 0.0f);
        probes[count].CaptureOffset = Math::Vector4(-probe->BoxOffset, probe->Parallax ? 1.0f : 0.0f);
        probes[count].Extents = sphere ? Math::Vector4(probe->Radius, probe->Radius, probe->Radius, 1.0f) : Math::Vector4(probe->Extents, 0.0f);
        probes[count].Data = Math::Vector4(static_cast<float>(index), probe->Intensity, std::max(probe->BlendDistance, 0.01f), 0.0f);
        count++;
    }
    return count;
}
