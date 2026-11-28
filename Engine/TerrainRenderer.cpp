#include "TerrainRenderer.h"
#include <cstring>
#include "TerrainComponent.h"
#include "DeviceResources.h"
#include "DefaultMaterial.h"
#include "Shader.h"
#include "Texture.h"
#include "iRender.h"
#include "RenderManager.h"
#include "PerspectiveCamera.h"
#include "Logger.h"
#include "TimeManager.h"
#include "ObjectManager.h"
#include "GameObject.h"
#include "CharacterControllerComponent.h"
#include "ProfilerManager.h"
#include "GpuProfiler.h"
#include "SceneManager.h"
#include "Scene.h"
#include <algorithm>
#include <cmath>
#include <set>

TerrainRenderer::Brush TerrainRenderer::s_brush;
TerrainRenderer::DebugView TerrainRenderer::s_debugView = TerrainRenderer::DebugView::None;
bool TerrainRenderer::s_showGrid = false;
int TerrainRenderer::s_lastPatchCount = 0;
int TerrainRenderer::s_lastGrassBlades = 0;

namespace
{
    constexpr int MaxLods = 16;
    constexpr UINT HeightSlot = 64;
    constexpr UINT NodeSlot = 71;
    constexpr UINT LayerAlbedoSlot = 72;
    constexpr UINT LayerNormalSlot = 80;
    constexpr UINT LayerMaskSlot = 88;
    constexpr UINT LayerAOSlot = 96;
    constexpr UINT TerrainSamplerSlot = 5;
    constexpr UINT TerrainDetailSamplerSlot = 6;
    constexpr UINT GrassBladeTextureSlot = 104;
    constexpr int MaxBladesPerTile = 4096;
    constexpr int MaxGrassInstances = 3000000;

    // SpectralTerrain (b3), the layout of the cbuffer in SpectralTerrain.hlsli
    struct TerrainConstants
    {
        Math::Matrix ToWorld;
        Math::Matrix ToTerrain;
        float Resolution;
        float CellSize;
        float LayerCount;
        float PatchQuads;
        Math::Vector3 CameraPosition;
        float HeightBlend;
        Math::Vector4 Morph[MaxLods];
        Math::Vector4 LayerParams[TerrainData::MaxLayers];
        Math::Vector4 LayerColor[TerrainData::MaxLayers];
        Math::Vector4 LayerSurface[TerrainData::MaxLayers];
        Math::Vector4 Brush;
        Math::Vector4 BrushParams;
        Math::Vector4 BrushColor;
        Math::Vector4 Detail;
        Math::Vector4 ColorMapParams;
        Math::Vector4 Flags;
        Math::Vector4 GrassTint[4];
        Math::Vector4 GrassLayers[4];
    };
    static_assert(sizeof(TerrainConstants) % 16 == 0, "Constant buffer size must be 16-byte aligned");

    // SpectralGrass (b4)
    struct GrassConstants
    {
        Math::Vector4 BaseColor;
        Math::Vector4 TipColor;
        Math::Vector4 DryColor;
        Math::Vector4 ChannelMask;
        Math::Vector4 LayerMask0;
        Math::Vector4 LayerMask1;
        float HeightMin;
        float HeightMax;
        float Width;
        float BladesPerTile;
        float TileSize;
        float Bend;
        float WindStrength;
        float WindSpeed;
        Math::Vector2 WindDirection;
        float Roughness;
        float NormalBlend;
        float MaxDistance;
        float Segments;
        float Variation;
        float InteractorCount;
        Math::Vector4 Interactors[4];
        Math::Vector4 Shape; // x = clumping, y = clump size, z = tiles in GrassTiles this draw
        Math::Vector4 Look;  // x = translucency, y = field variation, z = shadow pass: smallest blade width (0 = camera pass)
        Math::Vector4 Blade; // x = roundness, y = built-in blade detail, z = 1 with a blade texture
    };
    static_assert(sizeof(GrassConstants) % 16 == 0, "Constant buffer size must be 16-byte aligned");

    struct CameraConstants
    {
        Math::Matrix ViewProjection;
        Math::Vector4 CameraPosition;
    };

    struct GrassTile
    {
        Math::Vector4 Placement;
        Math::Vector4 Density;
    };

    // A structured buffer the CPU fills every draw
    struct DynamicBuffer
    {
        Microsoft::WRL::ComPtr<ID3D11Buffer> Buffer;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> View;
        UINT Capacity = 0;

        bool Update(ID3D11DeviceContext* context, const void* data, UINT count, UINT stride)
        {
            if (count == 0)
            {
                return false;
            }
            if (count > Capacity)
            {
                Capacity = std::max(count, std::max(Capacity * 2, 64u));
                D3D11_BUFFER_DESC desc{};
                desc.ByteWidth = Capacity * stride;
                desc.Usage = D3D11_USAGE_DYNAMIC;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                desc.StructureByteStride = stride;
                Buffer.Reset();
                View.Reset();
                if (FAILED(Render::GetDevice()->CreateBuffer(&desc, nullptr, Buffer.GetAddressOf())) ||
                    FAILED(Render::GetDevice()->CreateShaderResourceView(Buffer.Get(), nullptr, View.GetAddressOf())))
                {
                    Capacity = 0;
                    return false;
                }
            }
            D3D11_MAPPED_SUBRESOURCE mapped;
            if (FAILED(context->Map(Buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
                return false;
            }
            memcpy(mapped.pData, data, static_cast<size_t>(count) * stride);
            context->Unmap(Buffer.Get(), 0);
            return true;
        }
    };

    struct Globals
    {
        Microsoft::WRL::ComPtr<ID3D11VertexShader> TerrainVS;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> TerrainPS;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ShadowHolePS;
        Microsoft::WRL::ComPtr<ID3D11VertexShader> GrassVS;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> GrassPS;
        Microsoft::WRL::ComPtr<ID3D11Buffer> PatchIndices[2]; // 32 and 16 quads per side
        UINT PatchIndexCount[2]{};
        Microsoft::WRL::ComPtr<ID3D11Buffer> TerrainConstantBuffer;
        Microsoft::WRL::ComPtr<ID3D11Buffer> GrassConstantBuffer;
        Microsoft::WRL::ComPtr<ID3D11Buffer> MaterialConstantBuffer;
        Microsoft::WRL::ComPtr<ID3D11Buffer> CameraConstantBuffer;
        Microsoft::WRL::ComPtr<ID3D11Buffer> ShaderParameterBuffer;
        UINT ShaderParameterBufferSize = 0;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> AnisotropicSampler;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> DetailSampler;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> ClampSampler;
        DynamicBuffer Patches[2];
        DynamicBuffer GrassTiles;
        std::set<const Shader*> WarnedShaders;
        bool Ready = false;
    };
    Globals g;

    struct Selection
    {
        std::vector<Math::Vector4> Patches[2]; // Full patches, quarter patches
    };

    struct SelectContext
    {
        const TerrainData* Data;
        Math::Vector3 Camera;
        float Ranges[MaxLods];
        const float (*Planes)[4]; // Null = no frustum culling
        Selection* Out;
    };

    bool BoxIntersectsSphere(const Math::Vector3& low, const Math::Vector3& high, const Math::Vector3& center, float radius)
    {
        const float dx = std::max(std::max(low.x - center.x, 0.0f), center.x - high.x);
        const float dy = std::max(std::max(low.y - center.y, 0.0f), center.y - high.y);
        const float dz = std::max(std::max(low.z - center.z, 0.0f), center.z - high.z);
        return dx * dx + dy * dy + dz * dz <= radius * radius;
    }

    bool BoxOutsidePlanes(const Math::Vector3& low, const Math::Vector3& high, const float (*planes)[4])
    {
        if (!planes)
        {
            return false;
        }
        for (int i = 0; i < 4; i++)
        {
            const float* p = planes[i];
            const float x = p[0] >= 0.0f ? high.x : low.x;
            const float y = p[1] >= 0.0f ? high.y : low.y;
            const float z = p[2] >= 0.0f ? high.z : low.z;
            if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f)
            {
                return true;
            }
        }
        return false;
    }

    // A sun cascade's casters that the previous (sharper) cascade covers: inside 78% of its sphere the view reads only
    // that one, like ShadowManager::DrawInstances' coveredBox. Center, radius and sun direction in terrain space
    struct ShadowCover
    {
        bool Enabled = false;
        Math::Vector3 Center;
        float Radius = 0.0f;
        Math::Vector3 Sun;
        // The cascade's own sphere: the view reads the cascade only inside it. A shadow map is a prism along the sun,
        // its side planes keep everything up and down that prism (a long ellipse over the ground under a low sun)
        bool HasSphere = false;
        Math::Vector3 SphereCenter;
        float SphereRadius = 0.0f;
    };

    // The box swept along the sun until it is drop meters lower: its bounding box
    void SweptBox(const Math::Vector3& sun, const Math::Vector3& low, const Math::Vector3& high, float drop, Math::Vector3& a, Math::Vector3& b)
    {
        const Math::Vector3 sweep = sun * (drop / std::max(std::fabs(sun.y), 0.15f));
        a = Math::Vector3(std::min(low.x, low.x + sweep.x), std::min(low.y, low.y + sweep.y), std::min(low.z, low.z + sweep.z));
        b = Math::Vector3(std::max(high.x, high.x + sweep.x), std::max(high.y, high.y + sweep.y), std::max(high.z, high.z + sweep.z));
    }

    // Nothing of the box nor its shadow (swept drop meters down along the sun) is inside the cascade's sphere
    bool OutsideCascadeSphere(const ShadowCover& cover, const Math::Vector3& low, const Math::Vector3& high, float drop)
    {
        if (!cover.HasSphere)
        {
            return false;
        }
        Math::Vector3 a, b;
        SweptBox(cover.Sun, low, high, drop, a, b);
        return !BoxIntersectsSphere(a, b, cover.SphereCenter, cover.SphereRadius);
    }

    // The box and where its shadow falls (swept along the sun until it is drop meters lower) inside the covered part
    bool CoveredByPreviousCascade(const ShadowCover& cover, const Math::Vector3& low, const Math::Vector3& high, float drop)
    {
        if (!cover.Enabled)
        {
            return false;
        }
        Math::Vector3 a, b;
        SweptBox(cover.Sun, low, high, drop, a, b);
        const float dx = std::max(std::fabs(a.x - cover.Center.x), std::fabs(b.x - cover.Center.x));
        const float dy = std::max(std::fabs(a.y - cover.Center.y), std::fabs(b.y - cover.Center.y));
        const float dz = std::max(std::fabs(a.z - cover.Center.z), std::fabs(b.z - cover.Center.z));
        return dx * dx + dy * dy + dz * dz < cover.Radius * cover.Radius;
    }

    // CDLOD selection. Returns false when the node is out of its LOD's range (its parent covers it)
    bool SelectNode(const SelectContext& c, int level, int nx, int nz)
    {
        const TerrainData& data = *c.Data;
        const int nodeCells = TerrainData::PatchQuads << level;
        const int x0 = nx * nodeCells;
        const int z0 = nz * nodeCells;
        if (x0 >= data.Resolution || z0 >= data.Resolution || data.IsNodeEmpty(level, nx, nz))
        {
            return true; // Past the terrain's edge or all holes (a segment that isn't there): nothing to draw
        }
        const Math::Vector2 bounds = data.GetNodeBounds(level, nx, nz);
        const Math::Vector3 low(x0 * data.CellSize, bounds.x, z0 * data.CellSize);
        const Math::Vector3 high(std::min(x0 + nodeCells, data.Resolution) * data.CellSize, bounds.y, std::min(z0 + nodeCells, data.Resolution) * data.CellSize);
        if (!BoxIntersectsSphere(low, high, c.Camera, c.Ranges[level]))
        {
            return false;
        }
        if (BoxOutsidePlanes(low, high, c.Planes))
        {
            return true;
        }
        if (level == 0 || !BoxIntersectsSphere(low, high, c.Camera, c.Ranges[level - 1]))
        {
            c.Out->Patches[0].push_back(Math::Vector4(static_cast<float>(x0), static_cast<float>(z0), static_cast<float>(level), 0.0f));
            return true;
        }
        for (int child = 0; child < 4; child++)
        {
            const int cx = nx * 2 + (child & 1);
            const int cz = nz * 2 + (child >> 1);
            if (!SelectNode(c, level - 1, cx, cz))
            {
                // The child's area at this node's LOD: a quarter patch
                const int childCells = nodeCells / 2;
                const int childX = cx * childCells;
                const int childZ = cz * childCells;
                if (childX < data.Resolution && childZ < data.Resolution)
                {
                    c.Out->Patches[1].push_back(Math::Vector4(static_cast<float>(childX), static_cast<float>(childZ), static_cast<float>(level), 0.0f));
                }
            }
        }
        return true;
    }

    void Select(const TerrainData& data, const Math::Vector3& camera, const float* ranges, const float (*planes)[4], Selection& out)
    {
        SelectContext c{ &data, camera, {}, planes, &out };
        const int levels = std::min(data.GetLodLevels(), MaxLods);
        for (int i = 0; i < levels; i++)
        {
            c.Ranges[i] = ranges[i];
        }
        const int top = levels - 1;
        const int side = data.GetNodesPerSide(top);
        for (int nz = 0; nz < side; nz++)
        {
            for (int nx = 0; nx < side; nx++)
            {
                if (!SelectNode(c, top, nx, nz))
                {
                    const int cells = TerrainData::PatchQuads << top;
                    out.Patches[0].push_back(Math::Vector4(static_cast<float>(nx * cells), static_cast<float>(nz * cells), static_cast<float>(top), 0.0f));
                }
            }
        }
    }

    void ComputeRanges(const TerrainData& data, float lodDistance, float* ranges, Math::Vector4* morph)
    {
        const int levels = std::min(data.GetLodLevels(), MaxLods);
        const float first = TerrainData::PatchQuads * data.CellSize * std::max(lodDistance, 1.2f);
        float previous = 0.0f;
        for (int level = 0; level < MaxLods; level++)
        {
            ranges[level] = first * static_cast<float>(1 << std::min(level, 20));
            const float end = ranges[level];
            const float start = previous + (end - previous) * 0.65f;
            const bool top = level >= levels - 1;
            // The coarsest LOD has nothing to morph into
            morph[level] = Math::Vector4(top ? 1e9f : start, top ? 1e9f + 1.0f : end, static_cast<float>(1 << std::min(level, 20)), 0.0f);
            previous = end;
        }
    }

    void FillConstants(TerrainComponent* terrain, const TerrainData& data, const Math::Matrix& toWorld, const Math::Vector3& camera, const Math::Vector4* morph, TerrainConstants& c)
    {
        // Zeroed bytes, not TerrainConstants{}: Math::Vector4's constructor sets w = 1, which left an unused brush
        // at radius 1 and black ground tints for missing grass types
        std::memset(&c, 0, sizeof(c));
        c.ToWorld = toWorld;
        c.ToTerrain = toWorld.GetInverse();
        c.Resolution = static_cast<float>(data.Resolution);
        c.CellSize = data.CellSize;
        const auto& layers = terrain->GetLayers();
        const int layerCount = std::min(static_cast<int>(layers.size()), TerrainData::MaxLayers);
        c.LayerCount = static_cast<float>(layerCount);
        c.PatchQuads = static_cast<float>(TerrainData::PatchQuads);
        c.CameraPosition = camera;
        const auto& settings = terrain->GetSettings();
        c.HeightBlend = settings.HeightBlend;
        for (int i = 0; i < MaxLods; i++)
        {
            c.Morph[i] = morph[i];
        }
        for (int i = 0; i < layerCount; i++)
        {
            const TerrainLayer& layer = layers[i];
            uint32_t flags = 0;
            Math::Vector3 tint(0.45f, 0.42f, 0.38f);
            float roughness = 0.9f;
            float metallic = 0.0f;
            if (layer.Material)
            {
                auto& materialSettings = layer.Material->GetMaterialSettings();
                tint = Math::Vector3(materialSettings.Color.x, materialSettings.Color.y, materialSettings.Color.z);
                roughness = materialSettings.Roughness;
                metallic = materialSettings.Metallic;
                if (layer.Material->GetTexture(DefaultMaterial::BaseColor)) flags |= 1;
                if (layer.Material->GetTexture(DefaultMaterial::Normal)) flags |= 2;
                if (layer.Material->GetTexture(DefaultMaterial::Roughness)) flags |= 4;
                if (materialSettings.CombinedMaterialTexture) flags |= 8;
                if (layer.Material->GetTexture(DefaultMaterial::AmbientOcclusion)) flags |= 32;
            }
            if (layer.Triplanar) flags |= 16;
            c.LayerParams[i] = Math::Vector4(1.0f / std::max(layer.TileSize, 0.01f), layer.HeightBlend, layer.NormalStrength, static_cast<float>(flags));
            c.LayerColor[i] = Math::Vector4(tint.x, tint.y, tint.z, layer.HeightOffset);
            c.LayerSurface[i] = Math::Vector4(roughness, metallic, layer.TriplanarSteepness, layer.AOStrength);
        }
        const TerrainRenderer::Brush& brush = TerrainRenderer::GetBrush();
        if (brush.Terrain == terrain && brush.Radius > 0.0f)
        {
            c.Brush = Math::Vector4(brush.Center.x, brush.Center.y, brush.Center.z, brush.Radius);
            c.BrushParams = Math::Vector4(brush.Hardness, brush.Strength, 0.0f, 0.0f);
            c.BrushColor = brush.Color;
        }
        c.Detail = Math::Vector4(settings.MacroVariation, settings.FarStart, settings.FarRange, settings.FarScale);
        const bool hasColorMap = terrain->GetColorMap() && terrain->GetColorMap()->GetResourceView() && settings.ColorMapStrength > 0.0f;
        c.ColorMapParams = Math::Vector4(settings.ColorMapStrength, hasColorMap ? 1.0f : 0.0f, settings.ColorMapDistance, 0.0f);
        c.Flags = Math::Vector4(data.HasHoles() ? 1.0f : 0.0f, static_cast<float>(TerrainRenderer::GetDebugView()), TerrainRenderer::ShowGrid() ? 1.0f : 0.0f, 0.0f);
        const auto& grassTypes = terrain->GetGrassTypes();
        for (int g = 0; g < TerrainData::MaxGrassTypes; g++)
        {
            c.GrassLayers[g] = Math::Vector4(-1.0f, 0.0f, 0.0f, 0.0f);
            if (g < static_cast<int>(grassTypes.size()) && grassTypes[g].Enabled)
            {
                const TerrainGrassType& grass = grassTypes[g];
                const Math::Vector3 color = grass.BaseColor * 0.55f + grass.TipColor * 0.45f;
                c.GrassTint[g] = Math::Vector4(color.x, color.y, color.z, grass.GroundTint);
                c.GrassLayers[g] = Math::Vector4(static_cast<float>(grass.Layer), grass.LayerDensity, grass.FieldVariation, 0.0f);
            }
        }
    }

    void CreatePatchIndices(ID3D11Device* device, int quads, Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer, UINT& count)
    {
        std::vector<uint32_t> indices;
        indices.reserve(static_cast<size_t>(quads) * quads * 6);
        const int stride = TerrainData::PatchQuads + 1; // Vertex ids use the full patch's row length
        const auto index = [stride](int x, int z) { return static_cast<uint32_t>(z * stride + x); };
        for (int z = 0; z < quads; z++)
        {
            for (int x = 0; x < quads; x++)
            {
                // Diagonal from (x + 1, z) to (x, z + 1), like the collision
                indices.push_back(index(x, z));
                indices.push_back(index(x + 1, z));
                indices.push_back(index(x, z + 1));
                indices.push_back(index(x + 1, z));
                indices.push_back(index(x + 1, z + 1));
                indices.push_back(index(x, z + 1));
            }
        }
        count = static_cast<UINT>(indices.size());
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.ByteWidth = static_cast<UINT>(indices.size() * sizeof(uint32_t));
        desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA initial{};
        initial.pSysMem = indices.data();
        device->CreateBuffer(&desc, &initial, buffer.GetAddressOf());
    }

    template<typename T>
    bool CreateStage(ID3D11Device* device, const char* entry, const char* profile, Microsoft::WRL::ComPtr<T>& out)
    {
        std::string errors;
        auto code = Shader::CompileBuiltIn(Shader::TerrainBuiltInSource(), "SpectralTerrain", entry, profile, errors);
        if (!code)
        {
            Logger::Error("Terrain shader {} failed to compile:\n{}", entry, errors);
            return false;
        }
        HRESULT hr;
        if constexpr (std::is_same_v<T, ID3D11VertexShader>)
        {
            hr = device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, out.GetAddressOf());
        }
        else
        {
            hr = device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, out.GetAddressOf());
        }
        if (FAILED(hr))
        {
            Logger::Error("Terrain shader {} could not be created", entry);
            return false;
        }
        return true;
    }

    // The project shader of a terrain, when it is a terrain shader that compiled
    Shader* GetTerrainShader(TerrainComponent* terrain)
    {
        const std::shared_ptr<Shader>& shader = terrain->GetShader();
        if (!shader || !shader->GetPixelShader())
        {
            return nullptr;
        }
        if (!shader->IsTerrainShader())
        {
            if (g.WarnedShaders.insert(shader.get()).second)
            {
                Logger::Warning("Shader {} is not a terrain shader (it doesn't include SpectralTerrain.hlsli), the terrain uses the standard one", shader->GetFilename());
            }
            return nullptr;
        }
        return shader.get();
    }

    ID3D11ShaderResourceView* FallbackView(bool normal)
    {
        return normal ? DefaultMaterial::m_materialGlobals.m_flatNormalTexture.Get() : DefaultMaterial::m_materialGlobals.m_whiteTexture.Get();
    }

    void BindMaps(ID3D11DeviceContext* context, const TerrainData& data, TerrainComponent* terrain, bool pixelStage)
    {
        ID3D11ShaderResourceView* colorMap = terrain->GetColorMap() && terrain->GetColorMap()->GetResourceView() ? terrain->GetColorMap()->GetResourceView().Get() : FallbackView(false);
        ID3D11ShaderResourceView* maps[7] = { data.HeightSRV.Get(), data.NormalSRV.Get(), data.SplatSRV[0].Get(), data.SplatSRV[1].Get(), data.HoleSRV.Get(), data.GrassSRV.Get(), colorMap };
        context->VSSetShaderResources(HeightSlot, 7, maps);
        if (pixelStage)
        {
            context->PSSetShaderResources(HeightSlot, 7, maps);
        }
    }

    // The grass's vertex stage reads the layers' base color too (blade roots take on the ground's color)
    void BindLayers(ID3D11DeviceContext* context, TerrainComponent* terrain, bool vertexAlbedo = false)
    {
        ID3D11ShaderResourceView* views[TerrainData::MaxLayers * 4]{};
        const auto& layers = terrain->GetLayers();
        for (int i = 0; i < TerrainData::MaxLayers; i++)
        {
            std::shared_ptr<Texture> textures[4];
            if (i < static_cast<int>(layers.size()) && layers[i].Material)
            {
                textures[0] = layers[i].Material->GetTexture(DefaultMaterial::BaseColor);
                textures[1] = layers[i].Material->GetTexture(DefaultMaterial::Normal);
                textures[2] = layers[i].Material->GetTexture(DefaultMaterial::Roughness);
                textures[3] = layers[i].Material->GetTexture(DefaultMaterial::AmbientOcclusion);
            }
            for (int t = 0; t < 4; t++)
            {
                ID3D11ShaderResourceView* view = textures[t] && textures[t]->GetResourceView() ? textures[t]->GetResourceView().Get() : FallbackView(t == 1);
                views[t * TerrainData::MaxLayers + i] = view;
            }
        }
        context->PSSetShaderResources(LayerAlbedoSlot, TerrainData::MaxLayers, &views[0]);
        context->PSSetShaderResources(LayerNormalSlot, TerrainData::MaxLayers, &views[TerrainData::MaxLayers]);
        context->PSSetShaderResources(LayerMaskSlot, TerrainData::MaxLayers, &views[TerrainData::MaxLayers * 2]);
        context->PSSetShaderResources(LayerAOSlot, TerrainData::MaxLayers, &views[TerrainData::MaxLayers * 3]);
        if (vertexAlbedo)
        {
            context->VSSetShaderResources(LayerAlbedoSlot, TerrainData::MaxLayers, &views[0]);
        }
    }

    // A project shader's own textures and Material cbuffer. Returns the slots it bound, cleared after the draw
    std::vector<UINT> BindShaderValues(ID3D11DeviceContext* context, TerrainComponent* terrain, Shader* shader)
    {
        std::vector<UINT> slots;
        for (const Shader::TextureSlot& slot : shader->GetTextures())
        {
            if (slot.PixelSlot < 0)
            {
                continue;
            }
            auto& textures = terrain->GetShaderTextures();
            auto it = textures.find(slot.Name);
            ID3D11ShaderResourceView* view = nullptr;
            if (it != textures.end() && it->second && it->second->GetResourceView())
            {
                view = it->second->GetResourceView().Get();
            }
            else
            {
                std::string lower = slot.Name;
                for (char& ch : lower) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
                view = FallbackView(lower.find("normal") != std::string::npos);
            }
            context->PSSetShaderResources(slot.PixelSlot, 1, &view);
            slots.push_back(static_cast<UINT>(slot.PixelSlot));
        }
        const unsigned int size = shader->GetParameterBufferSize();
        if (size > 0)
        {
            if (!g.ShaderParameterBuffer || g.ShaderParameterBufferSize != size)
            {
                g.ShaderParameterBuffer.Reset();
                Render::CreateConstantBuffer(Render::GetDevice(), size, g.ShaderParameterBuffer);
                g.ShaderParameterBufferSize = size;
            }
            std::vector<uint8_t> bytes(size, 0);
            auto& values = terrain->GetShaderParameters();
            for (const Shader::Parameter& parameter : shader->GetParameters())
            {
                if (parameter.Offset + sizeof(float) * parameter.Components > size)
                {
                    continue;
                }
                auto it = values.find(parameter.Name);
                const float* value = it != values.end() ? &it->second.x : parameter.Default;
                memcpy(bytes.data() + parameter.Offset, value, sizeof(float) * parameter.Components);
            }
            Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 2, g.ShaderParameterBuffer, bytes.data(), context);
        }
        return slots;
    }

    // Characters near the camera push the grass, in terrain space
    int GatherInteractors(TerrainComponent* terrain, const Math::Vector3& cameraLocal, Math::Vector4* out)
    {
        struct Candidate { Math::Vector3 Position; float Distance; };
        std::vector<Candidate> candidates;
        for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
        {
            if (!object->IsActive() || !object->GetComponentOfType<CharacterControllerComponent>())
            {
                continue;
            }
            const Math::Vector3 local = terrain->WorldToTerrain(object->GetPosition());
            candidates.push_back({ local, (local - cameraLocal).LengthSquared() });
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.Distance < b.Distance; });
        const int count = std::min(static_cast<int>(candidates.size()), 4);
        for (int i = 0; i < count; i++)
        {
            out[i] = Math::Vector4(candidates[i].Position.x, candidates[i].Position.y, candidates[i].Position.z, 0.8f);
        }
        return count;
    }

    // Local frustum side planes of a view projection (terrain space), like DeferredPipeline's culling. The matrix is
    // stored transposed, the way the camera's and the shadow cascades' are
    void TerrainFrustumPlanes(const Math::Matrix& toWorld, Math::Matrix viewProjection, float planes[4][4])
    {
        viewProjection.Transpose(); // Back to row vector layout: clip = position * matrix
        const Math::Matrix local = toWorld * viewProjection;
        for (int plane = 0; plane < 4; plane++)
        {
            const int axis = plane / 2;
            const float sign = plane % 2 == 0 ? 1.0f : -1.0f;
            for (int r = 0; r < 4; r++)
            {
                planes[plane][r] = local.data[r][3] + sign * local.data[r][axis];
            }
        }
    }

    // The tiles of one grass type around the camera and inside the planes, thinned with the distance to the camera.
    // The shadow pass builds them from the same camera, so its blades are the ones the camera pass draws.
    // Returns the instance count
    UINT BuildGrassTiles(const TerrainData& data, const TerrainGrassType& grass, int type, const Math::Vector3& camera,
        const float (*planes)[4], float maxDistance, std::vector<GrassTile>& tiles, const ShadowCover* cover = nullptr)
    {
        const float tileSize = TerrainData::GrassTileCells * data.CellSize;
        const int tilesPerSide = data.GetGrassTilesPerSide();
        const float fullBlades = std::min(grass.Density * tileSize * tileSize, static_cast<float>(MaxBladesPerTile));
        const int layer = grass.Layer >= 0 && grass.Layer < TerrainData::MaxLayers ? grass.Layer : -1;
        const int tx0 = std::clamp(static_cast<int>((camera.x - maxDistance) / tileSize), 0, tilesPerSide);
        const int tz0 = std::clamp(static_cast<int>((camera.z - maxDistance) / tileSize), 0, tilesPerSide);
        const int tx1 = std::clamp(static_cast<int>((camera.x + maxDistance) / tileSize) + 1, 0, tilesPerSide);
        const int tz1 = std::clamp(static_cast<int>((camera.z + maxDistance) / tileSize) + 1, 0, tilesPerSide);
        tiles.clear();
        float first = 0.0f;
        for (int tz = tz0; tz < tz1 && first <= MaxGrassInstances; tz++)
        {
            for (int tx = tx0; tx < tx1; tx++)
            {
                const auto& highest = data.GetGrassTileMax(tx, tz);
                float density = highest[type] / 255.0f;
                if (layer >= 0)
                {
                    density = std::max(density, highest[4 + layer] / 255.0f * grass.LayerDensity);
                }
                density = std::min(density, 1.0f);
                if (density < 0.01f)
                {
                    continue;
                }
                const int nodeX = tx * TerrainData::GrassTileCells / TerrainData::PatchQuads;
                const int nodeZ = tz * TerrainData::GrassTileCells / TerrainData::PatchQuads;
                const Math::Vector2 bounds = data.GetNodeBounds(0, nodeX, nodeZ);
                // Clumped blades move up to about a clump's size out of their tile
                // and lean up to about 0.8 of their height out of it (bend, wind, pushers). Without the lean the tiles at
                // the screen's edges were culled while their blades still reached into view, and popped in and out
                const float pad = (grass.Clumping > 0.0f ? grass.ClumpSize : 0.0f) + grass.HeightMax * 0.85f;
                const Math::Vector3 low(tx * tileSize - pad, bounds.x, tz * tileSize - pad);
                const Math::Vector3 high(low.x + tileSize + pad * 2.0f, bounds.y + grass.HeightMax * 1.25f, low.z + tileSize + pad * 2.0f);
                const float dx = std::max(std::max(low.x - camera.x, 0.0f), camera.x - high.x);
                const float dy = std::max(std::max(low.y - camera.y, 0.0f), camera.y - high.y);
                const float dz = std::max(std::max(low.z - camera.z, 0.0f), camera.z - high.z);
                const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (distance > maxDistance || BoxOutsidePlanes(low, high, planes))
                {
                    continue;
                }
                // Shadow pass: blades the previous cascade already covers (their shadow lands within about their
                // height, more on slopes)
                if (cover && (CoveredByPreviousCascade(*cover, low, high, high.y - low.y + grass.HeightMax * 2.0f)
                    || OutsideCascadeSphere(*cover, low, high, high.y - low.y + grass.HeightMax * 2.0f)))
                {
                    continue;
                }
                // Thins out with distance, the shader widens the remaining blades. The grass VS uses the same curve per blade
                // (bladeLod), this count is only the most any blade of the tile keeps
                const float nearDistance = 10.0f;
                const float lod = std::min(1.0f, std::pow(nearDistance / std::max(distance, nearDistance), 1.35f));
                const float count = std::max(fullBlades * density * lod, 1.0f);
                // Density.y = the tile's distance, for the segment levels (GroupGrassTiles)
                tiles.push_back({ Math::Vector4(tx * tileSize, tz * tileSize, count, first), Math::Vector4(density, distance, 0.0f, 0.0f) });
                first += std::ceil(count);
                if (first > MaxGrassInstances)
                {
                    break;
                }
            }
        }
        return static_cast<UINT>(first);
    }

    // One draw per segment level: distant blades are a few pixels tall, their curve needs fewer segments. The
    // tiles are reordered by level, each group's Placement.w counts its instances from 0 (SV_InstanceID doesn't add a
    // draw's start instance). Levels change per tile at fixed distances
    struct GrassTileGroup
    {
        int Segments;
        UINT FirstTile;
        UINT TileCount;
        UINT Instances;
    };

    // Distances where tiles switch to fewer segments
    constexpr float GrassSegmentSwitches[2] = { 15.0f, 40.0f };

    int GrassSegmentsAt(int segments, float distance)
    {
        if (distance < GrassSegmentSwitches[0])
        {
            return segments;
        }
        if (distance < GrassSegmentSwitches[1])
        {
            return std::max((segments + 1) / 2, std::min(segments, 2));
        }
        return std::max(segments / 4, 1);
    }

    // Over the last 20% before a switch a tile's blades bend into the next level's shape (the grass VS's geomorph), so
    // the switch changes nothing on screen. Returns 0..1 and the next level's segments
    float GrassSegmentMorph(int segments, float distance, int& coarse)
    {
        coarse = GrassSegmentsAt(segments, distance);
        for (float at : GrassSegmentSwitches)
        {
            if (distance < at)
            {
                const int next = GrassSegmentsAt(segments, at + 0.01f);
                if (next == coarse)
                {
                    return 0.0f;
                }
                coarse = next;
                return std::clamp((distance - at * 0.8f) / (at * 0.2f), 0.0f, 1.0f);
            }
        }
        return 0.0f;
    }

    std::vector<GrassTileGroup> GroupGrassTiles(std::vector<GrassTile>& tiles, int segments)
    {
        std::vector<GrassTileGroup> groups;
        std::stable_sort(tiles.begin(), tiles.end(), [segments](const GrassTile& a, const GrassTile& b)
        {
            return GrassSegmentsAt(segments, a.Density.y) > GrassSegmentsAt(segments, b.Density.y);
        });
        for (UINT i = 0; i < static_cast<UINT>(tiles.size()); i++)
        {
            const int level = GrassSegmentsAt(segments, tiles[i].Density.y);
            if (groups.empty() || groups.back().Segments != level)
            {
                groups.push_back({ level, i, 0, 0 });
            }
            GrassTileGroup& group = groups.back();
            int coarse = level;
            tiles[i].Density.z = GrassSegmentMorph(segments, tiles[i].Density.y, coarse);
            tiles[i].Density.w = static_cast<float>(coarse);
            tiles[i].Placement.w = static_cast<float>(group.Instances);
            group.Instances += static_cast<UINT>(std::ceil(tiles[i].Placement.z));
            group.TileCount++;
        }
        return groups;
    }

    void FillGrassConstants(TerrainComponent* terrain, const TerrainData& data, const TerrainGrassType& grass, int type,
        float maxDistance, UINT tileCount, const Math::Vector4* interactors, int interactorCount, GrassConstants& c)
    {
        const auto& settings = terrain->GetSettings();
        const float tileSize = TerrainData::GrassTileCells * data.CellSize;
        const auto& weather = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
        const float windAngle = (settings.UseSceneWind ? weather.WindDirection : settings.WindDirection) * 0.0174533f;
        const float windScale = settings.UseSceneWind ? std::max(weather.WindStrength, 0.0f) : 1.0f;
        const int layer = grass.Layer >= 0 && grass.Layer < TerrainData::MaxLayers ? grass.Layer : -1;
        // Zeroed bytes, not GrassConstants{}: Math::Vector4's constructor sets w = 1, so every grass type's layer masks had
        // w = 1 and grew on paint layers 3 and 7 too (in 8 cell chunks, the tiles' maxima didn't count those layers),
        // and its channel mask also read grass type 4's painted density
        std::memset(&c, 0, sizeof(c));
        c.BaseColor = Math::Vector4(grass.BaseColor.x, grass.BaseColor.y, grass.BaseColor.z, 1.0f);
        c.TipColor = Math::Vector4(grass.TipColor.x, grass.TipColor.y, grass.TipColor.z, 1.0f);
        c.DryColor = Math::Vector4(grass.DryColor.x, grass.DryColor.y, grass.DryColor.z, grass.DryAmount);
        float* channel = &c.ChannelMask.x;
        channel[type] = 1.0f;
        if (layer >= 0)
        {
            float* layerMask = layer < 4 ? &c.LayerMask0.x : &c.LayerMask1.x;
            layerMask[layer % 4] = grass.LayerDensity;
        }
        c.HeightMin = grass.HeightMin;
        c.HeightMax = grass.HeightMax;
        c.Width = grass.Width;
        c.BladesPerTile = std::min(grass.Density * tileSize * tileSize, static_cast<float>(MaxBladesPerTile));
        c.TileSize = tileSize;
        c.Bend = grass.Bend;
        c.WindStrength = grass.WindStrength * windScale;
        c.WindSpeed = grass.WindSpeed;
        c.WindDirection = Math::Vector2(std::cos(windAngle), std::sin(windAngle));
        c.Roughness = grass.Roughness;
        c.NormalBlend = grass.NormalBlend;
        c.MaxDistance = maxDistance;
        c.Segments = static_cast<float>(std::clamp(grass.Segments, 1, 8));
        c.Variation = grass.Variation;
        c.InteractorCount = static_cast<float>(interactorCount);
        for (int i = 0; i < interactorCount && i < 4; i++)
        {
            c.Interactors[i] = interactors[i];
        }
        // The buffer can hold more than this draw wrote (it only grows, a discard leaves the rest undefined),
        // so the shader searches only the written tiles
        c.Shape = Math::Vector4(grass.Clumping, grass.ClumpSize, static_cast<float>(tileCount), 0.0f);
        // w: the smallest blade width in meters per meter of distance and pixel of view height (2 tan(fov / 2) times the
        // pixels asked for), the shader divides by the view's height
        const PerspectiveCamera* camera = RenderManager::GetInstance()->GetCamera();
        const float viewHeight = camera ? 2.0f * std::tan(camera->m_fov * 0.5f) : 0.0f;
        c.Look = Math::Vector4(std::clamp(grass.Translucency, 0.0f, 1.0f), grass.FieldVariation, 0.0f, std::max(grass.DistantThickness, 0.0f) * viewHeight);
        const bool bladeTexture = grass.BladeTexture && grass.BladeTexture->GetResourceView();
        c.Blade = Math::Vector4(std::clamp(grass.Roundness, 0.0f, 1.0f), std::clamp(grass.BladeDetail, 0.0f, 1.0f), bladeTexture ? 1.0f : 0.0f, std::clamp(grass.FaceCamera, 0.0f, 1.0f));
    }

    // Time and view size for the vertex stage (b1): the grass's wind reads Time
    void UpdateMaterialConstants(ID3D11DeviceContext* context)
    {
        DefaultMaterial::CustomConstantBuffer material{};
        material.color = Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
        material.roughness = 0.9f;
        material.texelDensity = 1.0f;
        material.time = TimeManager::GetLifeTime();
        material.boundsMin = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
        material.boundsMax = Math::Vector4(1.0f, 1.0f, 1.0f, 0.0f);
        D3D11_VIEWPORT viewport{};
        UINT viewportCount = 1;
        context->RSGetViewports(&viewportCount, &viewport);
        material.viewSize = Math::Vector4(viewport.Width, viewport.Height, 0.0f, 0.0f);
        DefaultMaterial::FillWeather(material);
        Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 1, g.MaterialConstantBuffer, &material, context);
        context->VSSetConstantBuffers(1, 1, g.MaterialConstantBuffer.GetAddressOf());
    }

    void DrawGrass(ID3D11DeviceContext* context, const DeviceResources& deviceResources, TerrainComponent* terrain, const TerrainData& data,
        const Math::Vector3& camera, const float (*planes)[4], int& blades)
    {
        auto& grassTypes = terrain->GetGrassTypes();
        if (grassTypes.empty() || !g.GrassVS || !g.GrassPS)
        {
            return;
        }
        const auto& settings = terrain->GetSettings();

        Math::Vector4 interactors[4]{};
        const int interactorCount = settings.GrassInteraction ? GatherInteractors(terrain, camera, interactors) : 0;

        context->VSSetShader(g.GrassVS.Get(), nullptr, 0);
        context->PSSetShader(g.GrassPS.Get(), nullptr, 0);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        context->RSSetState(deviceResources.GetNoCullingRasterizer());
        // Blade roots take on the ground's color
        BindLayers(context, terrain, true);
        ID3D11SamplerState* anisotropic = g.AnisotropicSampler.Get();
        context->VSSetSamplers(TerrainSamplerSlot, 1, &anisotropic);
        context->PSSetSamplers(TerrainSamplerSlot, 1, &anisotropic);
        // Drawn before the patches, which bind it too (the lighting pass leaves another sampler in s6)
        ID3D11SamplerState* detail = g.DetailSampler.Get();
        context->VSSetSamplers(TerrainDetailSamplerSlot, 1, &detail);
        context->PSSetSamplers(TerrainDetailSamplerSlot, 1, &detail);

        std::vector<GrassTile> tiles;
        for (int type = 0; type < static_cast<int>(grassTypes.size()) && type < TerrainData::MaxGrassTypes; type++)
        {
            const TerrainGrassType& grass = grassTypes[type];
            if (!grass.Enabled || grass.Density <= 0.0f)
            {
                continue;
            }
            const float maxDistance = grass.MaxDistance * settings.GrassDistanceScale;
            BuildGrassTiles(data, grass, type, camera, planes, maxDistance, tiles);
            const std::vector<GrassTileGroup> groups = GroupGrassTiles(tiles, std::clamp(grass.Segments, 1, 8));
            if (tiles.empty() || !g.GrassTiles.Update(context, tiles.data(), static_cast<UINT>(tiles.size()), sizeof(GrassTile)))
            {
                continue;
            }

            GrassConstants c;
            FillGrassConstants(terrain, data, grass, type, maxDistance, static_cast<UINT>(tiles.size()), interactors, interactorCount, c);
            context->VSSetShaderResources(NodeSlot, 1, g.GrassTiles.View.GetAddressOf());
            ID3D11ShaderResourceView* bladeTexture = c.Blade.z > 0.5f ? grass.BladeTexture->GetResourceView().Get() : nullptr;
            context->PSSetShaderResources(GrassBladeTextureSlot, 1, &bladeTexture);
            for (const GrassTileGroup& group : groups)
            {
                c.Segments = static_cast<float>(group.Segments);
                c.Shape.z = static_cast<float>(group.TileCount);
                c.Shape.w = static_cast<float>(group.FirstTile);
                Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 4, g.GrassConstantBuffer, &c, context);
                context->VSSetConstantBuffers(4, 1, g.GrassConstantBuffer.GetAddressOf());
                context->DrawInstanced(static_cast<UINT>(group.Segments) * 2 + 1, group.Instances, 0, 0);
                GpuProfiler::CountDraw(group.Instances, static_cast<unsigned long long>(group.Segments) * 2 - 1);
                blades += static_cast<int>(group.Instances);
            }
        }
    }

    // Grass into a sun shadow cascade: depth only, the camera's blades within the cascade. texelSize (meters) is the
    // cascade's, blades are drawn at least that wide so they don't break up into speckles
    void DrawGrassShadows(ID3D11DeviceContext* context, TerrainComponent* terrain, const TerrainData& data, const Math::Vector3& camera,
        const float (*planes)[4], float texelSize, const ShadowCover& cover)
    {
        auto& grassTypes = terrain->GetGrassTypes();
        if (grassTypes.empty() || !g.GrassVS)
        {
            return;
        }
        const auto& settings = terrain->GetSettings();
        Math::Vector4 interactors[4]{};
        const int interactorCount = settings.GrassInteraction ? GatherInteractors(terrain, camera, interactors) : 0;

        context->VSSetShader(g.GrassVS.Get(), nullptr, 0);
        context->PSSetShader(nullptr, nullptr, 0);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

        std::vector<GrassTile> tiles;
        for (int type = 0; type < static_cast<int>(grassTypes.size()) && type < TerrainData::MaxGrassTypes; type++)
        {
            const TerrainGrassType& grass = grassTypes[type];
            if (!grass.Enabled || !grass.CastShadows || grass.Density <= 0.0f)
            {
                continue;
            }
            const float maxDistance = grass.MaxDistance * settings.GrassDistanceScale;
            BuildGrassTiles(data, grass, type, camera, planes, maxDistance, tiles, &cover);
            // Same levels as the camera pass in the sharpest cascade, so the shadow blades match the drawn ones. Texels
            // of 2 cm and more can't show a blade's curve finely: half the segments there (the grass VS is most of the
            // shadow cost)
            const int segments = std::clamp(grass.Segments, 1, 8);
            const std::vector<GrassTileGroup> groups = GroupGrassTiles(tiles, texelSize >= 0.02f ? std::max((segments + 1) / 2, 1) : segments);
            if (tiles.empty() || !g.GrassTiles.Update(context, tiles.data(), static_cast<UINT>(tiles.size()), sizeof(GrassTile)))
            {
                continue;
            }
            GrassConstants c;
            FillGrassConstants(terrain, data, grass, type, maxDistance, static_cast<UINT>(tiles.size()), interactors, interactorCount, c);
            c.Look.z = texelSize;
            context->VSSetShaderResources(NodeSlot, 1, g.GrassTiles.View.GetAddressOf());
            for (const GrassTileGroup& group : groups)
            {
                c.Segments = static_cast<float>(group.Segments);
                c.Shape.z = static_cast<float>(group.TileCount);
                c.Shape.w = static_cast<float>(group.FirstTile);
                Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 4, g.GrassConstantBuffer, &c, context);
                context->VSSetConstantBuffers(4, 1, g.GrassConstantBuffer.GetAddressOf());
                context->DrawInstanced(static_cast<UINT>(group.Segments) * 2 + 1, group.Instances, 0, 0);
                GpuProfiler::CountDraw(group.Instances, static_cast<unsigned long long>(group.Segments) * 2 - 1);
            }
        }
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }
}

void TerrainRenderer::CreateResources(ID3D11Device* device)
{
    g = Globals();
    bool ok = CreateStage(device, "SpectralTerrainVSMain", "vs_5_0", g.TerrainVS);
    ok &= CreateStage(device, "PSMain", "ps_5_0", g.TerrainPS);
    CreateStage(device, "SpectralTerrainShadowPSMain", "ps_5_0", g.ShadowHolePS);
    CreateStage(device, "SpectralGrassVSMain", "vs_5_0", g.GrassVS);
    CreateStage(device, "SpectralGrassPSMain", "ps_5_0", g.GrassPS);

    CreatePatchIndices(device, TerrainData::PatchQuads, g.PatchIndices[0], g.PatchIndexCount[0]);
    CreatePatchIndices(device, TerrainData::PatchQuads / 2, g.PatchIndices[1], g.PatchIndexCount[1]);
    Render::CreateConstantBuffer(device, sizeof(TerrainConstants), g.TerrainConstantBuffer);
    Render::CreateConstantBuffer(device, sizeof(GrassConstants), g.GrassConstantBuffer);
    Render::CreateConstantBuffer(device, sizeof(DefaultMaterial::CustomConstantBuffer), g.MaterialConstantBuffer);
    Render::CreateConstantBuffer(device, sizeof(CameraConstants), g.CameraConstantBuffer);

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_ANISOTROPIC;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampler.MaxAnisotropy = 8;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    device->CreateSamplerState(&sampler, g.AnisotropicSampler.GetAddressOf());
    // Normal, roughness and AO maps of the layers: 8x on every map of every layer was the terrain's largest cost
    // (0.4 ms of about 1 at 1080p), blur at grazing angles shows on the base color, hardly on the others
    sampler.MaxAnisotropy = 2;
    device->CreateSamplerState(&sampler, g.DetailSampler.GetAddressOf());
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    device->CreateSamplerState(&sampler, g.ClampSampler.GetAddressOf());
    g.Ready = ok;
}

void TerrainRenderer::Forget(TerrainComponent* terrain)
{
    if (s_brush.Terrain == terrain)
    {
        s_brush.Terrain = nullptr;
    }
}

void TerrainRenderer::Render(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const std::vector<TerrainComponent*>& terrains, bool drawGrass)
{
    auto timer = ProfilerManager::GetInstance()->GetProfileObject("TerrainRenderer::Render");
    timer.StartTimer();
    // Passes without terrain (thumbnails) leave the last drawn counts alone
    if (!g.Ready || terrains.empty())
    {
        return;
    }
    s_lastPatchCount = 0;
    s_lastGrassBlades = 0;
    ID3D11Device* device = Render::GetDevice();

    // The camera constants the pass gave the vertex stage (scene, prefab view, probe capture), for the pixel stage too
    Microsoft::WRL::ComPtr<ID3D11Buffer> camera;
    context->VSGetConstantBuffers(0, 1, camera.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, camera.GetAddressOf());

    UpdateMaterialConstants(context);

    ID3D11SamplerState* anisotropic = g.AnisotropicSampler.Get();
    context->PSSetSamplers(TerrainSamplerSlot, 1, &anisotropic);
    ID3D11SamplerState* detail = g.DetailSampler.Get();
    context->PSSetSamplers(TerrainDetailSamplerSlot, 1, &detail);
    ID3D11SamplerState* clamp = g.ClampSampler.Get();
    context->VSSetSamplers(3, 1, &clamp);

    for (TerrainComponent* terrain : terrains)
    {
        TerrainData* data = terrain->GetData();
        if (!data || !data->IsValid())
        {
            continue;
        }
        data->Upload(device, context);
        if (!data->HeightSRV)
        {
            continue;
        }
        const Math::Matrix toWorld = terrain->GetTerrainToWorld();
        const Math::Vector3 cameraLocal = Render::GetCameraPosition().Transform(toWorld.GetInverse());
        float ranges[MaxLods];
        Math::Vector4 morph[MaxLods];
        ComputeRanges(*data, terrain->GetSettings().LodDistance, ranges, morph);
        float planes[4][4];
        TerrainFrustumPlanes(toWorld, Render::GetViewProjectionMatrix(), planes);
        Selection selection;
        Select(*data, cameraLocal, ranges, planes, selection);

        TerrainConstants constants;
        FillConstants(terrain, *data, toWorld, cameraLocal, morph, constants);
        // Also what the grass reads, when no patch is in view
        Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 3, g.TerrainConstantBuffer, &constants, context);
        context->VSSetConstantBuffers(3, 1, g.TerrainConstantBuffer.GetAddressOf());

        BindMaps(context, *data, terrain, true);
        // Grass before the ground: the terrain's pixel shader (every layer, near and far scale, noise) is its most
        // expensive one, and the depth test now skips it where blades already cover the ground. Drawn after the
        // patches, dense grass made the ground shade most of the screen for nothing
        if (drawGrass)
        {
            GpuScope(context, "Grass");
            DrawGrass(context, deviceResources, terrain, *data, cameraLocal, planes, s_lastGrassBlades);
        }

        Shader* shader = GetTerrainShader(terrain);
        context->VSSetShader(g.TerrainVS.Get(), nullptr, 0);
        context->PSSetShader(shader ? shader->GetPixelShader() : g.TerrainPS.Get(), nullptr, 0);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->RSSetState(deviceResources.GetBackfaceCullingRasterizer());
        BindLayers(context, terrain);
        std::vector<UINT> shaderSlots;
        if (shader)
        {
            shaderSlots = BindShaderValues(context, terrain, shader);
        }

        for (int kind = 0; kind < 2; kind++)
        {
            const auto& patches = selection.Patches[kind];
            if (patches.empty() || !g.Patches[kind].Update(context, patches.data(), static_cast<UINT>(patches.size()), sizeof(Math::Vector4)))
            {
                continue;
            }
            constants.PatchQuads = static_cast<float>(kind == 0 ? TerrainData::PatchQuads : TerrainData::PatchQuads / 2);
            Render::UpdateConstantBuffer(Render::SHADER_TYPE_PIXEL, 3, g.TerrainConstantBuffer, &constants, context);
            context->VSSetConstantBuffers(3, 1, g.TerrainConstantBuffer.GetAddressOf());
            context->VSSetShaderResources(NodeSlot, 1, g.Patches[kind].View.GetAddressOf());
            context->IASetIndexBuffer(g.PatchIndices[kind].Get(), DXGI_FORMAT_R32_UINT, 0);
            context->DrawIndexedInstanced(g.PatchIndexCount[kind], static_cast<UINT>(patches.size()), 0, 0, 0);
            GpuProfiler::CountDraw(static_cast<unsigned int>(patches.size()), g.PatchIndexCount[kind] / 3);
            s_lastPatchCount += static_cast<int>(patches.size());
        }

        ID3D11ShaderResourceView* nullView = nullptr;
        for (UINT slot : shaderSlots)
        {
            context->PSSetShaderResources(slot, 1, &nullView);
        }
    }

    // What the passes after this expect
    ID3D11ShaderResourceView* nullViews[41]{};
    context->PSSetShaderResources(HeightSlot, 41, nullViews); // Maps, the four layer texture arrays and the grass blade texture (t64-t104)
    context->VSSetShaderResources(HeightSlot, 16, nullViews); // Maps, nodes and the layers' base color (grass)
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->RSSetState(deviceResources.GetBackfaceCullingRasterizer());
}

void TerrainRenderer::RenderShadows(ID3D11DeviceContext* context, const std::vector<TerrainComponent*>& terrains, const Math::Matrix& viewProjection, float grassTexelSize,
    const Math::Vector4* sphere, const Math::Vector4* coveredBy, const Math::Vector3& sunDirection)
{
    if (!g.Ready || terrains.empty())
    {
        return;
    }
    // Put back for the shadow pass's mesh draws
    Microsoft::WRL::ComPtr<ID3D11VertexShader> previousVS;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> previousPS;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> previousLayout;
    Microsoft::WRL::ComPtr<ID3D11Buffer> previousConstants;
    Microsoft::WRL::ComPtr<ID3D11Buffer> previousMaterialConstants;
    context->VSGetShader(previousVS.GetAddressOf(), nullptr, nullptr);
    context->PSGetShader(previousPS.GetAddressOf(), nullptr, nullptr);
    context->IAGetInputLayout(previousLayout.GetAddressOf());
    context->VSGetConstantBuffers(0, 1, previousConstants.GetAddressOf());
    context->VSGetConstantBuffers(1, 1, previousMaterialConstants.GetAddressOf());
    if (grassTexelSize > 0.0f)
    {
        UpdateMaterialConstants(context);
    }

    CameraConstants cameraConstants{ viewProjection, Math::Vector4(Render::GetCameraPosition(), 1.0f) };
    Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 0, g.CameraConstantBuffer, &cameraConstants, context);
    ID3D11SamplerState* clamp = g.ClampSampler.Get();
    context->VSSetSamplers(3, 1, &clamp);
    context->VSSetShader(g.TerrainVS.Get(), nullptr, 0);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    for (TerrainComponent* terrain : terrains)
    {
        TerrainData* data = terrain->GetData();
        if (!data || !data->IsValid() || !terrain->GetSettings().CastShadows)
        {
            continue;
        }
        data->Upload(Render::GetDevice(), context);
        if (!data->HeightSRV)
        {
            continue;
        }
        const Math::Matrix toWorld = terrain->GetTerrainToWorld();
        const Math::Matrix toTerrain = toWorld.GetInverse();
        const Math::Vector3 cameraLocal = Render::GetCameraPosition().Transform(toTerrain);
        float ranges[MaxLods];
        Math::Vector4 morph[MaxLods];
        // Coarser than the camera's view. Culled by the shadow map's sides only, not by the camera's view: casters
        // outside the view still shadow it, but nothing outside the map's sides lands in it
        ComputeRanges(*data, terrain->GetSettings().LodDistance * 0.5f, ranges, morph);
        float planes[4][4];
        TerrainFrustumPlanes(toWorld, viewProjection, planes);
        Selection selection;
        Select(*data, cameraLocal, ranges, planes, selection);

        ShadowCover cover;
        cover.Sun = (sunDirection.Transform(toTerrain) - Math::Vector3(0.0f, 0.0f, 0.0f).Transform(toTerrain)).GetNormal();
        if (sphere)
        {
            cover.HasSphere = true;
            cover.SphereCenter = Math::Vector3(sphere->x, sphere->y, sphere->z).Transform(toTerrain);
            // The view moves its lookups a couple of texels along the normal
            cover.SphereRadius = sphere->w * 1.02f + 1.0f;
        }
        if (coveredBy)
        {
            const Math::Vector3 center(coveredBy->x, coveredBy->y, coveredBy->z);
            cover.Enabled = true;
            cover.Center = center.Transform(toTerrain);
            cover.Radius = coveredBy->w * 0.78f;
        }
        if (cover.Enabled || cover.HasSphere)
        {
            // Patches the previous cascade covers or out of this one's sphere. A patch's shadow can reach down to the
            // lowest ground (a ridge over a valley), it is swept that far
            const int top = data->GetLodLevels() - 1;
            float lowest = FLT_MAX;
            for (int nz = 0; nz < data->GetNodesPerSide(top); nz++)
            {
                for (int nx = 0; nx < data->GetNodesPerSide(top); nx++)
                {
                    lowest = std::min(lowest, data->GetNodeBounds(top, nx, nz).x);
                }
            }
            for (int kind = 0; kind < 2; kind++)
            {
                auto& patches = selection.Patches[kind];
                patches.erase(std::remove_if(patches.begin(), patches.end(), [&](const Math::Vector4& patch)
                {
                    const int level = static_cast<int>(patch.z);
                    const int nodeCells = TerrainData::PatchQuads << level;
                    const int cells = kind == 0 ? nodeCells : nodeCells / 2;
                    const int x0 = static_cast<int>(patch.x);
                    const int z0 = static_cast<int>(patch.y);
                    // The bounds of the node holding it (a quarter patch's parent): a larger box is only covered less often
                    const Math::Vector2 bounds = data->GetNodeBounds(level, x0 / nodeCells, z0 / nodeCells);
                    const Math::Vector3 low(x0 * data->CellSize, bounds.x, z0 * data->CellSize);
                    const Math::Vector3 high((x0 + cells) * data->CellSize, bounds.y, (z0 + cells) * data->CellSize);
                    const float drop = bounds.y - std::min(lowest, bounds.x);
                    return CoveredByPreviousCascade(cover, low, high, drop) || OutsideCascadeSphere(cover, low, high, drop);
                }), patches.end());
            }
        }
        TerrainConstants constants;
        FillConstants(terrain, *data, toWorld, cameraLocal, morph, constants);

        GpuScope(context, "Terrain shadow");
        const bool holes = data->HasHoles() && g.ShadowHolePS;
        context->PSSetShader(holes ? g.ShadowHolePS.Get() : nullptr, nullptr, 0);
        BindMaps(context, *data, terrain, holes);
        for (int kind = 0; kind < 2; kind++)
        {
            const auto& patches = selection.Patches[kind];
            if (patches.empty() || !g.Patches[kind].Update(context, patches.data(), static_cast<UINT>(patches.size()), sizeof(Math::Vector4)))
            {
                continue;
            }
            constants.PatchQuads = static_cast<float>(kind == 0 ? TerrainData::PatchQuads : TerrainData::PatchQuads / 2);
            Render::UpdateConstantBuffer(Render::SHADER_TYPE_VERTEX, 3, g.TerrainConstantBuffer, &constants, context);
            if (holes)
            {
                context->PSSetConstantBuffers(3, 1, g.TerrainConstantBuffer.GetAddressOf());
            }
            context->VSSetShaderResources(NodeSlot, 1, g.Patches[kind].View.GetAddressOf());
            context->IASetIndexBuffer(g.PatchIndices[kind].Get(), DXGI_FORMAT_R32_UINT, 0);
            context->DrawIndexedInstanced(g.PatchIndexCount[kind], static_cast<UINT>(patches.size()), 0, 0, 0);
            GpuProfiler::CountDraw(static_cast<unsigned int>(patches.size()), g.PatchIndexCount[kind] / 3);
        }

        if (grassTexelSize > 0.0f)
        {
            GpuScope(context, "Grass shadow");
            DrawGrassShadows(context, terrain, *data, cameraLocal, planes, grassTexelSize, cover);
            context->VSSetShader(g.TerrainVS.Get(), nullptr, 0);
        }
    }

    ID3D11ShaderResourceView* nullViews[8]{};
    context->VSSetShaderResources(HeightSlot, 8, nullViews);
    context->PSSetShaderResources(HeightSlot, 8, nullViews);
    context->VSSetShader(previousVS.Get(), nullptr, 0);
    context->PSSetShader(previousPS.Get(), nullptr, 0);
    context->IASetInputLayout(previousLayout.Get());
    context->VSSetConstantBuffers(0, 1, previousConstants.GetAddressOf());
    context->VSSetConstantBuffers(1, 1, previousMaterialConstants.GetAddressOf());
}
