#include "IrradianceVolumeManager.h"
#include "iRender.h"
#include "ProfilerManager.h"
#include "Logger.h"
#include "IOManager.h"
#include "SkyboxManager.h"
#include "Light.h"
#include "MathFunctions.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <execution>
#include <unordered_map>
namespace
{
    // Header of a .gi file. Followed by the probes' lattice points and offsets, the cells, the chunk and entry tables,
    // the side blocks, the irradiance rows and the used rows of the distance atlas
    struct BakedDataHeader
    {
        char Magic[4] = { 'S', 'G', 'I', '1' };
        // 2: ray traced, version 1 files were rendered cube maps and are baked again
        // 3: side map after the distances, no culled probes
        // 4: sparse cells, 16 bit distances
        uint32_t Version = 4;
        // What the volume asked for
        float Position[3] = {};
        float Extents[3] = {};
        float RequestedSpacing = 0.0f;
        float DetailDistance = 0.0f;
        uint32_t RaysPerProbe = 0;
        uint32_t DepthTileSize = IrradianceVolumeManager::DepthTileSize;
        // The grid that was built for it
        float Origin[3] = {};
        float Spacing = 0.0f;
        int32_t Level = 0;
        int32_t ChunkCounts[3] = {};
        uint32_t ProbeCount = 0;
        uint32_t CellCount = 0;
        uint32_t EntryCount = 0;
        uint32_t SideBlocks = 0;
    };

    Microsoft::WRL::ComPtr<ID3D11Texture2D> GetTexture(ID3D11ShaderResourceView* srv)
    {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        srv->GetResource(resource.GetAddressOf());
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        resource.As(&texture);
        return texture;
    }

    // Copies rows [0, height) of a texture to the CPU, tightly packed
    bool ReadRows(ID3D11DeviceContext* context, ID3D11Texture2D* texture, unsigned int height, unsigned int pixelSize, std::vector<uint8_t>& data)
    {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        desc.Height = height;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        context->GetDevice(device.GetAddressOf());
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf())))
        {
            return false;
        }
        const D3D11_BOX box{ 0, 0, 0, desc.Width, height, 1 };
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            return false;
        }
        const size_t rowSize = static_cast<size_t>(desc.Width) * pixelSize;
        data.resize(rowSize * height);
        for (unsigned int row = 0; row < height; row++)
        {
            memcpy(data.data() + rowSize * row, static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(mapped.RowPitch) * row, rowSize);
        }
        context->Unmap(staging.Get(), 0);
        return true;
    }

    // Written by IrradianceFilter_CS, read by the PBR pass
    Microsoft::WRL::ComPtr<ID3D11Texture2D> CreateTarget(ID3D11Device* device, unsigned int width, unsigned int height, DXGI_FORMAT format,
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv, Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>* uav)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
        ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), nullptr, srv.GetAddressOf()));
        if (uav)
        {
            ThrowIfFailed(device->CreateUnorderedAccessView(texture.Get(), nullptr, uav->GetAddressOf()));
        }
        return texture;
    }

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> LoadComputeShader(ID3D11Device* device, const char* name)
    {
        const std::vector<char> bytecode = Render::LoadShaderBytecode((IOManager::ExecutableDirectory / "shaders" / name).string());
        Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
        ThrowIfFailed(device->CreateComputeShader(bytecode.data(), bytecode.size(), nullptr, shader.GetAddressOf()));
        return shader;
    }

    Microsoft::WRL::ComPtr<ID3D11Buffer> CreateStructuredBuffer(ID3D11Device* device, UINT stride, UINT count, UINT bindFlags, const void* data)
    {
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.ByteWidth = stride * count;
        desc.BindFlags = bindFlags;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA initialData{};
        initialData.pSysMem = data;
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        ThrowIfFailed(device->CreateBuffer(&desc, data ? &initialData : nullptr, buffer.GetAddressOf()));
        return buffer;
    }

    // A read only structured buffer. Empty data gets one element of fill, structured buffers can't be empty
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> CreateReadBuffer(ID3D11Device* device, const void* data, UINT stride, size_t count, uint8_t fill)
    {
        std::vector<uint8_t> placeholder;
        if (count == 0)
        {
            placeholder.assign(stride, fill);
            data = placeholder.data();
            count = 1;
        }
        const Microsoft::WRL::ComPtr<ID3D11Buffer> buffer = CreateStructuredBuffer(device, stride, static_cast<UINT>(count), D3D11_BIND_SHADER_RESOURCE, data);
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        ThrowIfFailed(device->CreateShaderResourceView(buffer.Get(), nullptr, srv.GetAddressOf()));
        return srv;
    }

    Microsoft::WRL::ComPtr<ID3D11Buffer> CreateConstantBuffer(ID3D11Device* device, UINT size)
    {
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.ByteWidth = size;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        ThrowIfFailed(device->CreateBuffer(&desc, nullptr, buffer.GetAddressOf()));
        return buffer;
    }

    // A lattice point as a hash key, coordinates are below 2^21
    uint64_t LatticeKey(int x, int y, int z)
    {
        return static_cast<uint64_t>(x) | (static_cast<uint64_t>(y) << 21) | (static_cast<uint64_t>(z) << 42);
    }

    template <typename T>
    void WriteVector(std::ofstream& file, const std::vector<T>& data)
    {
        file.write(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(T));
    }

    template <typename T>
    void ReadVector(std::ifstream& file, std::vector<T>& data, size_t count)
    {
        data.resize(count);
        file.read(reinterpret_cast<char*>(data.data()), count * sizeof(T));
    }
}

void IrradianceVolumeManager::CreateResources(ID3D11Device* device)
{
    static_assert(MinRaysPerProbe % 256 == 0 && MaxRaysPerFrame % MaxRaysPerProbe == 0, "IrradianceFilter_CS reads the rays in groups of 256");
    static_assert(sizeof(TraceConstantBuffer) % 16 == 0 && sizeof(FilterConstantBuffer) % 16 == 0, "Constant buffers must be 16-byte aligned");
    static_assert(sizeof(GpuCell) == 48, "IrradianceVolume.hlsli reads a cell as three uint4");
    static_assert(ProbesPerRow == TilesPerRow, "The irradiance rows and the distance tiles share their probe layout");
    m_traceShader = LoadComputeShader(device, "IrradianceTrace_CS.cso");
    m_filterShader = LoadComputeShader(device, "IrradianceFilter_CS.cso");
    m_traceConstantBuffer = CreateConstantBuffer(device, sizeof(TraceConstantBuffer));
    m_filterConstantBuffer = CreateConstantBuffer(device, sizeof(FilterConstantBuffer));

    D3D11_SAMPLER_DESC samplerDesc{};
    samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
    ThrowIfFailed(device->CreateSamplerState(&samplerDesc, m_sampler.GetAddressOf()));

    // Filled for the ray count in use when tracing
    m_rayDirectionBuffer = CreateStructuredBuffer(device, sizeof(Math::Vector4), MaxRaysPerProbe, D3D11_BIND_SHADER_RESOURCE, nullptr);
    ThrowIfFailed(device->CreateShaderResourceView(m_rayDirectionBuffer.Get(), nullptr, m_rayDirectionSRV.GetAddressOf()));
    m_rayDirectionCount = 0;

    const Microsoft::WRL::ComPtr<ID3D11Buffer> rayBuffer = CreateStructuredBuffer(device, sizeof(Math::Vector4), MaxRaysPerFrame,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, nullptr);
    ThrowIfFailed(device->CreateShaderResourceView(rayBuffer.Get(), nullptr, m_raySRV.GetAddressOf()));
    ThrowIfFailed(device->CreateUnorderedAccessView(rayBuffer.Get(), nullptr, m_rayUAV.GetAddressOf()));
    m_jobBuffer = CreateStructuredBuffer(device, sizeof(JobProbe), MaxProbesPerFrame, D3D11_BIND_SHADER_RESOURCE, nullptr);
    ThrowIfFailed(device->CreateShaderResourceView(m_jobBuffer.Get(), nullptr, m_jobSRV.GetAddressOf()));
    m_lightBuffer = CreateStructuredBuffer(device, sizeof(RayLight), MaxRayLights, D3D11_BIND_SHADER_RESOURCE, nullptr);
    ThrowIfFailed(device->CreateShaderResourceView(m_lightBuffer.Get(), nullptr, m_lightSRV.GetAddressOf()));

    // Something valid to bind before the first grid
    m_probeCount = 0;
    CreateProbeResources(device);
    UploadCells(device);
}

void IrradianceVolumeManager::CreateProbeResources(ID3D11Device* device)
{
    m_probeRows = std::max((static_cast<unsigned int>(m_probeCount) + ProbesPerRow - 1) / ProbesPerRow, 1u);
    // 256 probes per row: six directions, then the probe's offset
    CreateTarget(device, IrradianceTexels * ProbesPerRow, m_probeRows, DXGI_FORMAT_R16G16B16A16_FLOAT, m_irradianceSRV, &m_irradianceUAV);
    CreateTarget(device, IrradianceTexels * ProbesPerRow, m_probeRows, DXGI_FORMAT_R16G16B16A16_FLOAT, m_irradianceCopySRV, nullptr);
    // DepthTileSize x DepthTileSize tiles, TilesPerRow per row
    CreateTarget(device, TilesPerRow * DepthTileSize, m_probeRows * DepthTileSize, DXGI_FORMAT_R16G16_UNORM, m_distanceSRV, &m_distanceUAV);

    D3D11_TEXTURE2D_DESC classification{};
    classification.Width = ClassificationTexels * ProbesPerRow;
    classification.Height = m_probeRows;
    classification.MipLevels = 1;
    classification.ArraySize = 1;
    classification.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    classification.SampleDesc.Count = 1;
    classification.Usage = D3D11_USAGE_DEFAULT;
    classification.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    m_classificationTexture.Reset();
    m_classificationUAV.Reset();
    m_classificationReadback.Reset();
    ThrowIfFailed(device->CreateTexture2D(&classification, nullptr, m_classificationTexture.GetAddressOf()));
    ThrowIfFailed(device->CreateUnorderedAccessView(m_classificationTexture.Get(), nullptr, m_classificationUAV.GetAddressOf()));
    classification.Usage = D3D11_USAGE_STAGING;
    classification.BindFlags = 0;
    classification.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ThrowIfFailed(device->CreateTexture2D(&classification, nullptr, m_classificationReadback.GetAddressOf()));
}

void IrradianceVolumeManager::UploadCells(ID3D11Device* device)
{
    // An empty grid has one cell of probe 0, the shader never reads it without baked data
    m_cellSRV = CreateReadBuffer(device, m_cells.data(), sizeof(uint32_t) * 4, m_cells.size() * 3, 0);
    m_chunkSRV = CreateReadBuffer(device, m_chunks.data(), sizeof(uint32_t) * 2, m_chunks.size(), 0);
    m_entrySRV = CreateReadBuffer(device, m_entries.data(), sizeof(uint32_t), m_entries.size(), 0);
    m_sideSRV = CreateReadBuffer(device, m_sides.data(), sizeof(uint32_t), m_sides.size() / 4, 0xFF);
}

unsigned int IrradianceVolumeManager::ClampRaysPerProbe(int rays)
{
    const int rounded = (std::clamp(rays, MinRaysPerProbe, MaxRaysPerProbe) + 128) / 256 * 256;
    return static_cast<unsigned int>(std::clamp(rounded, MinRaysPerProbe, MaxRaysPerProbe));
}

void IrradianceVolumeManager::SubmitVolume(IrradianceVolume* volume)
{
    m_submitted.push_back(volume);
}

void IrradianceVolumeManager::ComputeFrame()
{
    const Math::Vector3 size = m_volume->Extents * 2.0f;
    const float sizes[3] = { size.x, size.y, size.z };
    int cells[3];
    for (int axis = 0; axis < 3; axis++)
    {
        cells[axis] = std::max(static_cast<int>(std::ceil(sizes[axis] / m_spacing)), 1);
    }
    // Chunks as large as the levels allow, but not larger than the box: a small room stays one or a few chunks
    const int longest = std::max(cells[0], std::max(cells[1], cells[2]));
    m_level = 0;
    while (m_level < MaxLevel && (2 << m_level) <= longest)
    {
        m_level++;
    }
    const int chunkCells = 1 << m_level;
    for (int axis = 0; axis < 3; axis++)
    {
        m_chunkCounts[axis] = (cells[axis] + chunkCells - 1) / chunkCells;
    }
    // The lattice starts where a full grid over the box would (centered on it) and the chunks reach past the far side.
    // It is shifted off round numbers: level geometry sits on the same round numbers as the probes would, and a probe
    // exactly on a floor or wall sees nothing useful, the surface is at its camera, front and back face both read as
    // right there and relocation can't tell which side is open
    m_origin = m_volume->Position - Math::Vector3(cells[0] * m_spacing * 0.5f, cells[1] * m_spacing * 0.5f, cells[2] * m_spacing * 0.5f)
        + Math::Vector3(0.071f, 0.053f, 0.037f) * m_spacing;
}

float IrradianceVolumeManager::RefineDistance(int level) const
{
    // A cell of level l next to a leaf of level l - 2 would need that leaf's parent (level l - 1) split, so geometry
    // within RefineDistance(l - 1) of the parent, which lies within a cell size of level l - 1 of our cell. Growing
    // the distance by that much per level splits our cell as well: neighbours never differ by more than one level
    const float detail = m_volume ? std::max(m_volume->DetailDistance, 0.0f) : 2.0f;
    return detail + m_spacing * static_cast<float>((1 << level) - 2);
}

bool IrradianceVolumeManager::BuildCells()
{
    ProfileFunction
    struct Node
    {
        int32_t X, Y, Z;	// lowest corner, in finest cells
        int32_t Level;
    };
    const int chunkCells = 1 << m_level;
    std::vector<Node> current;
    for (int z = 0; z < m_chunkCounts[2]; z++)
    {
        for (int y = 0; y < m_chunkCounts[1]; y++)
        {
            for (int x = 0; x < m_chunkCounts[0]; x++)
            {
                current.push_back(Node{ x * chunkCells, y * chunkCells, z * chunkCells, m_level });
            }
        }
    }
    // Only geometry inside the box counts, a room's walls seen from outside don't need probes. Cells outside the box
    // stay as large as their chunk: the chunks reach past the box, and splitting them there gave a small room twice
    // the probes of a full grid. Their neighbours inside can be more than a level finer, only the fade outside the
    // box (a spacing) samples there
    const Math::Vector3 boxMin = m_volume->Position - m_volume->Extents;
    const Math::Vector3 boxMax = m_volume->Position + m_volume->Extents;
    std::vector<Node> leaves;
    for (int level = m_level; level > 0; level--)
    {
        const float margin = RefineDistance(level);
        const float size = m_spacing * static_cast<float>(1 << level);
        std::vector<uint8_t> split(current.size(), 0);
        std::for_each(std::execution::par, current.begin(), current.end(), [&](const Node& node)
        {
            const Math::Vector3 low = m_origin + Math::Vector3(static_cast<float>(node.X), static_cast<float>(node.Y), static_cast<float>(node.Z)) * m_spacing;
            if (low.x >= boxMax.x || low.y >= boxMax.y || low.z >= boxMax.z || low.x + size <= boxMin.x || low.y + size <= boxMin.y || low.z + size <= boxMin.z)
            {
                return;
            }
            const Math::Vector3 clipMin(std::max(low.x - margin, boxMin.x), std::max(low.y - margin, boxMin.y), std::max(low.z - margin, boxMin.z));
            const Math::Vector3 clipMax(std::min(low.x + size + margin, boxMax.x), std::min(low.y + size + margin, boxMax.y), std::min(low.z + size + margin, boxMax.z));
            if (clipMin.x <= clipMax.x && clipMin.y <= clipMax.y && clipMin.z <= clipMax.z && m_scene.OverlapsBox(clipMin, clipMax))
            {
                split[&node - current.data()] = 1;
            }
        });
        std::vector<Node> next;
        const int half = 1 << (level - 1);
        for (size_t i = 0; i < current.size(); i++)
        {
            const Node& node = current[i];
            if (!split[i])
            {
                leaves.push_back(node);
                continue;
            }
            for (int child = 0; child < 8; child++)
            {
                next.push_back(Node{ node.X + (child & 1) * half, node.Y + ((child >> 1) & 1) * half, node.Z + (child >> 2) * half, level - 1 });
            }
        }
        current.swap(next);
    }
    leaves.insert(leaves.end(), current.begin(), current.end());
    // In z, y, x order of their corner, so a bake job's probes are close to each other
    std::sort(leaves.begin(), leaves.end(), [](const Node& a, const Node& b)
    {
        return a.Z != b.Z ? a.Z < b.Z : a.Y != b.Y ? a.Y < b.Y : a.X < b.X;
    });

    // Probes at the corners, each lattice point once
    std::unordered_map<uint64_t, uint32_t> probeIndices;
    probeIndices.reserve(leaves.size() * 2);
    m_probeCoords.clear();
    m_cells.assign(leaves.size(), GpuCell{});
    for (size_t i = 0; i < leaves.size(); i++)
    {
        const Node& node = leaves[i];
        const int size = 1 << node.Level;
        GpuCell& cell = m_cells[i];
        cell.Level = static_cast<uint32_t>(node.Level);
        cell.SideBlock = NoSides;
        for (int corner = 0; corner < 8; corner++)
        {
            const int x = node.X + (corner & 1) * size, y = node.Y + ((corner >> 1) & 1) * size, z = node.Z + (corner >> 2) * size;
            const auto [found, inserted] = probeIndices.try_emplace(LatticeKey(x, y, z), static_cast<uint32_t>(m_probeCoords.size()));
            if (inserted)
            {
                m_probeCoords.push_back({ x, y, z });
            }
            cell.Probes[corner] = found->second;
        }
        if (m_probeCoords.size() > static_cast<size_t>(MaxProbes))
        {
            return false;
        }
    }
    m_probeCount = static_cast<int>(m_probeCoords.size());

    // Per chunk a cube of entries at the size of its smallest cell
    const size_t chunkCount = static_cast<size_t>(m_chunkCounts[0]) * m_chunkCounts[1] * m_chunkCounts[2];
    std::vector<int> minLevels(chunkCount, m_level);
    const auto chunkOf = [&](const Node& node)
    {
        return static_cast<size_t>(node.X / chunkCells) + m_chunkCounts[0] * (static_cast<size_t>(node.Y / chunkCells) + m_chunkCounts[1] * static_cast<size_t>(node.Z / chunkCells));
    };
    for (const Node& node : leaves)
    {
        int& level = minLevels[chunkOf(node)];
        level = std::min(level, node.Level);
    }
    m_chunks.resize(chunkCount);
    uint32_t entryCount = 0;
    for (size_t chunk = 0; chunk < chunkCount; chunk++)
    {
        const uint32_t log2 = static_cast<uint32_t>(m_level - minLevels[chunk]);
        m_chunks[chunk] = { entryCount, log2 };
        entryCount += 1u << (3 * log2);
    }
    m_entries.assign(entryCount, 0);
    for (size_t i = 0; i < leaves.size(); i++)
    {
        const Node& node = leaves[i];
        const size_t chunk = chunkOf(node);
        const int resolution = 1 << m_chunks[chunk][1];
        const int unit = chunkCells / resolution;
        const int span = (1 << node.Level) / unit;
        const int lx = (node.X % chunkCells) / unit, ly = (node.Y % chunkCells) / unit, lz = (node.Z % chunkCells) / unit;
        for (int z = 0; z < span; z++)
        {
            for (int y = 0; y < span; y++)
            {
                for (int x = 0; x < span; x++)
                {
                    m_entries[m_chunks[chunk][0] + (lx + x) + resolution * ((ly + y) + resolution * (lz + z))] = static_cast<uint32_t>(i);
                }
            }
        }
    }
    return true;
}

int IrradianceVolumeManager::FindCell(double x, double y, double z) const
{
    const int chunkCells = 1 << m_level;
    const double grid[3] = { x, y, z };
    int chunk[3];
    double local[3];
    for (int axis = 0; axis < 3; axis++)
    {
        const double clamped = std::clamp(grid[axis], 0.0, static_cast<double>(m_chunkCounts[axis]) * chunkCells - 0.0001);
        chunk[axis] = std::min(static_cast<int>(clamped / chunkCells), m_chunkCounts[axis] - 1);
        local[axis] = clamped - static_cast<double>(chunk[axis]) * chunkCells;
    }
    const std::array<uint32_t, 2>& data = m_chunks[chunk[0] + m_chunkCounts[0] * (chunk[1] + static_cast<size_t>(m_chunkCounts[1]) * chunk[2])];
    const int resolution = 1 << data[1];
    const double unit = static_cast<double>(chunkCells) / resolution;
    int entry[3];
    for (int axis = 0; axis < 3; axis++)
    {
        entry[axis] = std::min(static_cast<int>(local[axis] / unit), resolution - 1);
    }
    return static_cast<int>(m_entries[data[0] + entry[0] + resolution * (entry[1] + static_cast<size_t>(resolution) * entry[2])]);
}

void IrradianceVolumeManager::ComputeProbeLevels()
{
    m_probeMinLevels.assign(m_probeCount, static_cast<uint8_t>(MaxLevel));
    m_probeMaxLevels.assign(m_probeCount, 0);
    for (const GpuCell& cell : m_cells)
    {
        for (uint32_t probe : cell.Probes)
        {
            m_probeMinLevels[probe] = std::min(m_probeMinLevels[probe], static_cast<uint8_t>(cell.Level));
            m_probeMaxLevels[probe] = std::max(m_probeMaxLevels[probe], static_cast<uint8_t>(cell.Level));
        }
    }

    // A probe hangs when one of the cells around it doesn't have it as a corner: it lies on that larger cell's face
    // or edge. The cells around a lattice point are found half a finest cell away from it in each diagonal direction
    // Cells outside the box are never split, the fine cells along the box's sides would hang on them. Those keep their
    // own light, only the fade outside the box can show the step
    m_hangingProbes.clear();
    const int chunkCells = 1 << m_level;
    const Math::Vector3 boxMin = m_volume ? m_volume->Position - m_volume->Extents : Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    const Math::Vector3 boxMax = m_volume ? m_volume->Position + m_volume->Extents : Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX);
    const auto outsideBox = [&](const GpuCell& cell)
    {
        const float size = m_spacing * static_cast<float>(1 << cell.Level);
        const Math::Vector3 low = GetGridPosition(cell.Probes[0]);
        return low.x >= boxMax.x || low.y >= boxMax.y || low.z >= boxMax.z || low.x + size <= boxMin.x || low.y + size <= boxMin.y || low.z + size <= boxMin.z;
    };
    for (int probe = 0; probe < m_probeCount; probe++)
    {
        const std::array<int32_t, 3>& c = m_probeCoords[probe];
        int best = -1;
        uint32_t bestLevel = 0;
        for (int k = 0; k < 8; k++)
        {
            const double x = c[0] + (k & 1 ? 0.5 : -0.5), y = c[1] + (k & 2 ? 0.5 : -0.5), z = c[2] + (k & 4 ? 0.5 : -0.5);
            if (x < 0.0 || y < 0.0 || z < 0.0 || x > m_chunkCounts[0] * chunkCells || y > m_chunkCounts[1] * chunkCells || z > m_chunkCounts[2] * chunkCells)
            {
                continue;
            }
            const int cellIndex = FindCell(x, y, z);
            const GpuCell& cell = m_cells[cellIndex];
            const std::array<int32_t, 3>& origin = m_probeCoords[cell.Probes[0]];
            const int size = 1 << cell.Level;
            bool corner = true;
            for (int axis = 0; axis < 3; axis++)
            {
                const int offset = c[axis] - origin[axis];
                corner = corner && (offset == 0 || offset == size);
            }
            if (!corner && (best < 0 || cell.Level > bestLevel) && !outsideBox(cell))
            {
                best = cellIndex;
                bestLevel = cell.Level;
            }
        }
        if (best >= 0)
        {
            m_hangingProbes.emplace_back(probe, best);
        }
    }
    std::stable_sort(m_hangingProbes.begin(), m_hangingProbes.end(), [&](const std::pair<int, int>& a, const std::pair<int, int>& b)
    {
        return m_cells[a.second].Level > m_cells[b.second].Level;
    });
}

long long IrradianceVolumeManager::GetDenseProbeCount() const
{
    if (!m_volume)
    {
        return 0;
    }
    const float spacing = std::max(m_volume->Spacing, 0.25f);
    const Math::Vector3 size = m_volume->Extents * 2.0f;
    return static_cast<long long>(std::ceil(size.x / spacing) + 1.0f) * static_cast<long long>(std::ceil(size.y / spacing) + 1.0f) *
        static_cast<long long>(std::ceil(size.z / spacing) + 1.0f);
}

void IrradianceVolumeManager::StartBake(ID3D11DeviceContext* context)
{
    ProfileFunction
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    const auto start = std::chrono::steady_clock::now();
    // The old light stays on screen until the new bake has its first bounce
    if (m_hasData)
    {
        m_display.Valid = true;
        m_display.Data = GetShaderData();
        m_display.Irradiance = m_irradianceSRV;
        m_display.Distance = m_distanceSRV;
        m_display.Sides = m_sideSRV;
        m_display.Chunks = m_chunkSRV;
        m_display.Entries = m_entrySRV;
        m_display.Cells = m_cellSRV;
    }
    m_hasData = false;

    // Built from the objects there are now, the scene may have changed since the last bake. The cells need it
    m_scene.Release();
    m_scene.Build(device.Get(), context);
    m_spacing = std::max(m_volume->Spacing, 0.25f);
    for (;;)
    {
        ComputeFrame();
        if (BuildCells())
        {
            break;
        }
        // Coarser if the box would need more probes than fit
        m_spacing *= 1.1f;
    }
    if (m_spacing > m_volume->Spacing * 1.01f)
    {
        Logger::Warning("GI volume needs too many probes at {} m spacing, using {} m (at most {} probes)", m_volume->Spacing, m_spacing, MaxProbes);
    }
    ComputeProbeLevels();
    // Every probe starts on its lattice point, the relocation passes move the ones in or near geometry
    m_probeOffsets.resize(m_probeCount);
    for (int probe = 0; probe < m_probeCount; probe++)
    {
        m_probeOffsets[probe] = Math::Vector4(0.0f, 0.0f, 0.0f, 1.0f + m_probeMaxLevels[probe]);
    }
    m_sides.clear();
    CreateProbeResources(device.Get());
    UploadCells(device.Get());

    m_bakedPosition = m_volume->Position;
    m_bakedExtents = m_volume->Extents;
    m_bakedSpacing = m_volume->Spacing;
    m_bakedDetailDistance = m_volume->DetailDistance;
    m_insideCount = 0;
    m_probeFlags.assign(m_probeCount, 0);
    m_pass = 0;
    m_nextProbe = 0;
    m_dataPath.clear();
    m_bakeStart = start;
    m_debugDirty = true;

    int levelCounts[MaxLevel + 1] = {};
    for (const GpuCell& cell : m_cells)
    {
        levelCounts[cell.Level]++;
    }
    std::string levels;
    for (int level = 0; level <= m_level; level++)
    {
        levels += std::format("{}{} of {:g} m", level > 0 ? ", " : "", levelCounts[level], m_spacing * static_cast<float>(1 << level));
    }
    Logger::Info("GI volume: {} probes in {} cells ({}), {} x {} x {} chunks, {} hanging probes. A full grid would have {} probes. Took {:.2f} s",
        m_probeCount, m_cells.size(), levels, m_chunkCounts[0], m_chunkCounts[1], m_chunkCounts[2], m_hangingProbes.size(), GetDenseProbeCount(),
        std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count());
}

Math::Vector3 IrradianceVolumeManager::GetGridPosition(int index) const
{
    const std::array<int32_t, 3>& c = m_probeCoords[index];
    return m_origin + Math::Vector3(static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2])) * m_spacing;
}

Math::Vector3 IrradianceVolumeManager::GetProbePosition(int index) const
{
    Math::Vector3 position = GetGridPosition(index);
    if (index < static_cast<int>(m_probeOffsets.size()))
    {
        const Math::Vector4& offset = m_probeOffsets[index];
        position += Math::Vector3(offset.x, offset.y, offset.z);
    }
    return position;
}

IrradianceVolumeManager::BakeJob IrradianceVolumeManager::Update(ID3D11DeviceContext* context)
{
    // A frame that baked and still finished early can take more probes, a slow one fewer. Adjusted by the whole frame,
    // so the GPU's share and everything else the editor draws count as well
    const auto now = std::chrono::steady_clock::now();
    const float frameTime = std::chrono::duration<float>(now - m_lastUpdate).count();
    m_lastUpdate = now;
    if (m_bakedLastFrame)
    {
        if (frameTime < BakeFrameTime * 0.9f)
        {
            m_probesPerFrame = std::min(m_probesPerFrame * 1.25f + 0.5f, static_cast<float>(MaxProbesPerFrame));
        }
        else if (frameTime > BakeFrameTime * 1.1f)
        {
            m_probesPerFrame = std::max(m_probesPerFrame * 0.8f, 1.0f);
        }
    }
    m_bakedLastFrame = false;

    IrradianceVolume* volume = m_submitted.empty() ? nullptr : m_submitted.front();
    m_submitted.clear();
    if (volume != m_volume)
    {
        m_volume = volume;
        m_gridDirty = true;
        m_hasData = false;
        m_display = DisplayData{};
        m_stableFrames = 0;
    }
    if (!m_volume)
    {
        m_pass = RelocationPasses + Bounces;
        m_saveRequested = false;
        m_scene.Release();
        return BakeJob{};
    }

    const bool changed = (m_volume->Position - m_lastPosition).LengthSquared() > 0.000001f ||
        (m_volume->Extents - m_lastExtents).LengthSquared() > 0.000001f || m_volume->Spacing != m_lastSpacing ||
        m_volume->DetailDistance != m_lastDetailDistance || m_volume->RaysPerProbe != m_lastRaysPerProbe;
    if (changed)
    {
        m_lastPosition = m_volume->Position;
        m_lastExtents = m_volume->Extents;
        m_lastSpacing = m_volume->Spacing;
        m_lastDetailDistance = m_volume->DetailDistance;
        m_lastRaysPerProbe = m_volume->RaysPerProbe;
        m_stableFrames = 0;
        m_gridDirty = true;
    }
    else
    {
        m_stableFrames++;
    }

    if (m_volume->BakeRequested || m_bakeRequested)
    {
        m_volume->BakeRequested = false;
        m_bakeRequested = false;
        m_gridDirty = true;
        // Kept until the grid is rebuilt, which waits while the box is still moving
        m_forceBake = true;
    }

    if (m_gridDirty && m_stableFrames >= 10)
    {
        m_gridDirty = false;
        // The same rays per frame as before, as probes
        const unsigned int rays = ClampRaysPerProbe(m_volume->RaysPerProbe);
        m_probesPerFrame = std::max(m_probesPerFrame * m_raysPerProbe / rays, 1.0f);
        m_raysPerProbe = rays;
        // The bake button always bakes, anything else (scene loaded, box moved) uses the file when it matches
        const bool forceBake = m_forceBake;
        m_forceBake = false;
        if (!forceBake && m_useBakedFiles && LoadBakedData(context, GetBakedDataPath()))
        {
            m_pass = RelocationPasses + Bounces;
            m_bakeFinished = true;
        }
        else
        {
            StartBake(context);
        }
    }

    if (m_saveRequested && !IsBaking())
    {
        m_saveRequested = false;
        const std::filesystem::path path = GetBakedDataPath();
        if (m_useBakedFiles && m_hasData && path != m_dataPath && SaveBakedData(context, path))
        {
            m_dataPath = path;
        }
    }

    BakeJob job;
    job.Relocation = m_pass < RelocationPasses;
    job.Bounce = std::max(m_pass - RelocationPasses, 0);
    if (IsBaking() && !m_gridDirty)
    {
        // The first relocation pass looks at every probe, later ones only at the probes that moved (the others would
        // see the same and stay). The bounces skip the probes stuck inside geometry
        const int count = std::min(static_cast<int>(m_probesPerFrame), std::min(MaxProbesPerFrame, MaxRaysPerFrame / static_cast<int>(m_raysPerProbe)));
        int index = m_nextProbe;
        for (; index < m_probeCount && static_cast<int>(job.Probes.size()) < count; index++)
        {
            const uint8_t flags = m_probeFlags[index];
            if (job.Relocation ? (m_pass == 0 || (flags & ProbeMoved)) : !(flags & ProbeInside))
            {
                job.Probes.push_back(index);
            }
        }
        job.NextProbe = index;
        job.EndsPass = index >= m_probeCount;
        m_bakedLastFrame = !job.Probes.empty();
    }

    // Reading back waits for the GPU, a few times a second is enough to watch a bake
    if (m_debugRequested && m_debugDirty && !m_gridDirty && now - m_lastDebugRead > std::chrono::milliseconds(300))
    {
        ReadDebugProbes(context);
        m_debugDirty = false;
        m_lastDebugRead = now;
    }
    m_debugRequested = false;
    return job;
}

void IrradianceVolumeManager::TraceProbes(ID3D11DeviceContext* context, const BakeJob& job, const std::vector<const Light*>& lights, const SkyboxManager& skybox)
{
    ProfileFunction
    if (job.Probes.empty())
    {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    if (!m_scene.IsBuilt())
    {
        m_scene.Build(device.Get(), context);
    }
    if (m_rayDirectionCount != m_raysPerProbe)
    {
        // Spherical Fibonacci: evenly spread, so every ray stands for the same solid angle
        std::vector<Math::Vector4> directions(m_raysPerProbe);
        const float goldenAngle = 3.14159265f * (3.0f - std::sqrt(5.0f));
        for (unsigned int ray = 0; ray < m_raysPerProbe; ray++)
        {
            const float z = 1.0f - (2.0f * ray + 1.0f) / m_raysPerProbe;
            const float radius = std::sqrt(std::max(1.0f - z * z, 0.0f));
            const float angle = goldenAngle * ray;
            directions[ray] = Math::Vector4(std::cos(angle) * radius, std::sin(angle) * radius, z, 0.0f);
        }
        const D3D11_BOX box{ 0, 0, 0, static_cast<UINT>(sizeof(Math::Vector4) * m_raysPerProbe), 1, 1 };
        context->UpdateSubresource(m_rayDirectionBuffer.Get(), 0, &box, directions.data(), 0, 0);
        m_rayDirectionCount = m_raysPerProbe;
    }

    const int probeCount = std::min(static_cast<int>(job.Probes.size()), std::min(MaxProbesPerFrame, MaxRaysPerFrame / static_cast<int>(m_raysPerProbe)));
    std::vector<JobProbe> probes(MaxProbesPerFrame);
    for (int i = 0; i < probeCount; i++)
    {
        const int index = job.Probes[i];
        const uint32_t bits = static_cast<uint32_t>(index);
        float indexBits;
        memcpy(&indexBits, &bits, sizeof(indexBits));
        probes[i].Position = Math::Vector4(GetProbePosition(index), indexBits);
        probes[i].Offset = m_probeOffsets[index];
        // 1.5 times the diagonal of the largest cell it is a corner of (VolumeProbeMaxDistance in the shader)
        probes[i].Data = Math::Vector4(m_spacing * static_cast<float>(1 << m_probeMaxLevels[index]) * 1.5f * 1.7320508f, 0.0f, 0.0f, 0.0f);
    }
    context->UpdateSubresource(m_jobBuffer.Get(), 0, nullptr, probes.data(), 0, 0);

    std::vector<RayLight> rayLights(MaxRayLights);
    const unsigned int lightCount = static_cast<unsigned int>(std::min<size_t>(lights.size(), MaxRayLights));
    for (unsigned int i = 0; i < lightCount; i++)
    {
        const Light* light = lights[i];
        const Math::Vector4 color = light->Color.GetNormalizedColor();
        rayLights[i].Position = Math::Vector4(light->Position, light->GetRange());
        rayLights[i].Direction = Math::Vector4(light->Direction, light->CastShadows ? 1.0f : 0.0f);
        rayLights[i].Color = Math::Vector4(color.x, color.y, color.z, light->Attenuation);
        rayLights[i].Data = Math::Vector4(static_cast<float>(light->Type),
            std::cos(Math::ConvertToRadians(light->InnerConeAngle)), std::cos(Math::ConvertToRadians(light->OuterConeAngle)), 0.0f);
    }
    context->UpdateSubresource(m_lightBuffer.Get(), 0, nullptr, rayLights.data(), 0, 0);

    // The first bounce sees direct light only, a room must not be lit by sky it can't see. Later ones add the
    // volume's light so far, read from a copy because this job writes the volume
    const unsigned int traceMode = job.Relocation ? 0u : job.Bounce == 0 ? 1u : 2u;
    if (traceMode == 2)
    {
        context->CopyResource(GetTexture(m_irradianceCopySRV.Get()).Get(), GetTexture(m_irradianceSRV.Get()).Get());
    }
    // The PBR pass reads the volume, it can't be written while bound there
    ID3D11ShaderResourceView* nullSRVs[24] = {};
    context->PSSetShaderResources(0, 24, nullSRVs);

    TraceConstantBuffer trace{};
    trace.ProbeCount = static_cast<uint32_t>(probeCount);
    trace.RayCount = m_raysPerProbe;
    trace.LightCount = lightCount;
    trace.Mode = traceMode;
    trace.VolumeOrigin = Math::Vector4(m_origin, m_spacing);
    trace.VolumeCounts = Math::Vector4(static_cast<float>(m_chunkCounts[0]), static_cast<float>(m_chunkCounts[1]), static_cast<float>(m_chunkCounts[2]),
        m_volume ? m_volume->Intensity : 1.0f);
    if (m_volume)
    {
        trace.VolumeBoxMin = Math::Vector4(m_volume->Position - m_volume->Extents, 0.0f);
        trace.VolumeBoxMax = Math::Vector4(m_volume->Position + m_volume->Extents, 0.0f);
    }
    // The 512 sky cube at 32 x 32, the size the old cube map captures saw it at
    trace.SceneSettings = Math::Vector4(m_scene.GetDiagonal(), 4.0f, m_sides.empty() ? 0.0f : static_cast<float>(SideResolution),
        static_cast<float>(1 << m_level));
    context->UpdateSubresource(m_traceConstantBuffer.Get(), 0, nullptr, &trace, 0, 0);

    ID3D11ShaderResourceView* traceSRVs[16] = {
        m_scene.GetTopNodeSRV(), m_scene.GetInstanceSRV(), m_scene.GetNodeSRV(), m_scene.GetTriangleSRV(), m_scene.GetMaterialSRV(),
        m_lightSRV.Get(), m_jobSRV.Get(), m_rayDirectionSRV.Get(),
        skybox.GetSkyboxCubemap(), skybox.GetIrradianceCubemap(),
        traceMode == 2 ? m_irradianceCopySRV.Get() : nullptr, traceMode == 2 ? m_distanceSRV.Get() : nullptr,
        m_sideSRV.Get(), m_chunkSRV.Get(), m_entrySRV.Get(), m_cellSRV.Get() };
    context->CSSetShader(m_traceShader.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 1, m_traceConstantBuffer.GetAddressOf());
    context->CSSetShaderResources(0, 16, traceSRVs);
    context->CSSetSamplers(0, 1, m_sampler.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, m_rayUAV.GetAddressOf(), nullptr);
    context->Dispatch((probeCount * m_raysPerProbe + 63) / 64, 1, 1);
    ID3D11ShaderResourceView* nullCSSRVs[16] = {};
    context->CSSetShaderResources(0, 16, nullCSSRVs);
    ID3D11UnorderedAccessView* nullUAVs[3] = {};
    context->CSSetUnorderedAccessViews(0, 3, nullUAVs, nullptr);

    // The distances don't change between bounces, only the first one writes them
    FilterConstantBuffer filter{};
    filter.RayCount = m_raysPerProbe;
    filter.Mode = job.Relocation ? 0u : job.Bounce == 0 ? 1u : 2u;
    context->UpdateSubresource(m_filterConstantBuffer.Get(), 0, nullptr, &filter, 0, 0);
    ID3D11ShaderResourceView* filterSRVs[3] = { m_raySRV.Get(), m_rayDirectionSRV.Get(), m_jobSRV.Get() };
    ID3D11UnorderedAccessView* filterUAVs[3] = { m_irradianceUAV.Get(), m_distanceUAV.Get(), m_classificationUAV.Get() };
    context->CSSetShader(m_filterShader.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 1, m_filterConstantBuffer.GetAddressOf());
    context->CSSetShaderResources(0, 3, filterSRVs);
    context->CSSetUnorderedAccessViews(0, 3, filterUAVs, nullptr);
    context->Dispatch(probeCount, 1, 1);
    context->CSSetShaderResources(0, 3, nullCSSRVs);
    context->CSSetUnorderedAccessViews(0, 3, nullUAVs, nullptr);
    ID3D11Buffer* nullBuffer = nullptr;
    context->CSSetConstantBuffers(0, 1, &nullBuffer);
    context->CSSetShader(nullptr, nullptr, 0);
}

void IrradianceVolumeManager::MoveProbes(ID3D11DeviceContext* context, bool lastPass)
{
    context->CopyResource(m_classificationReadback.Get(), m_classificationTexture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(m_classificationReadback.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        Logger::Error("Could not read the GI probe classification back, probes stay where they are");
        return;
    }

    // DDGI's rules (Majercik et al. 2021), offsets stay within 0.45 of the spacing from the lattice point (the
    // spacing of the smallest cell the probe is a corner of):
    //  - back faces in more than a quarter of the directions: inside geometry, out through the nearest back face
    //  - closer than minimumDistance to a front face: toward the farthest front face, the most open direction, when
    //    that doesn't lead toward the nearest surface. Straight away from the nearest surface ran into the next
    //    wall in corners
    // A move that would leave the limit is not made at all, clamping it left probes in odd places
    int moved = 0;
    int inside = 0;
    for (int index = 0; index < m_probeCount; index++)
    {
        const uint8_t* rowStart = static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(mapped.RowPitch) * (index / ProbesPerRow);
        const float* row = reinterpret_cast<const float*>(rowStart) + (index % ProbesPerRow) * ClassificationTexels * 4;
        const Math::Vector3 backFace(row[0], row[1], row[2]);	// direction * distance to the nearest back face
        const float backFaceShare = row[3];
        const Math::Vector3 nearestFront(row[4], row[5], row[6]);	// direction * distance to the nearest front face
        const float nearestFrontDistance = row[7];
        const Math::Vector3 farthestFront(row[8], row[9], row[10]);
        const float farthestFrontDistance = row[11];

        const float spacing = m_spacing * static_cast<float>(1 << m_probeMinLevels[index]);
        const float minimumDistance = spacing * 0.25f;
        const float limit = spacing * 0.45f;
        Math::Vector4& offset = m_probeOffsets[index];
        uint8_t& flags = m_probeFlags[index];
        // The same rule the filter shader uses to drop a probe. Probes that weren't traced this pass still have
        // last pass's row, they didn't move since, so it is still right
        flags = backFaceShare > 0.25f ? ProbeInside : 0;
        Math::Vector3 position(offset.x, offset.y, offset.z);
        if (backFaceShare > 0.25f && backFace.LengthSquared() > 0.0f)
        {
            const float distance = backFace.Length();
            position += backFace * ((distance + minimumDistance * 0.5f) / distance);
            inside++;
        }
        else if (nearestFrontDistance < minimumDistance && farthestFrontDistance > 0.0f && nearestFront.Dot(farthestFront) <= 0.0f)
        {
            position += farthestFront * (std::min(farthestFrontDistance, minimumDistance) / farthestFrontDistance);
            moved++;
        }
        else
        {
            continue;
        }
        if (std::abs(position.x) < limit && std::abs(position.y) < limit && std::abs(position.z) < limit)
        {
            offset = Math::Vector4(position, offset.w);
            // Where it ends up hasn't been looked at yet
            flags = ProbeMoved;
        }
    }
    context->Unmap(m_classificationReadback.Get(), 0);

    m_debugDirty = true;
    if (!lastPass)
    {
        Logger::Info("GI volume relocation: {} probes moved away from surfaces, {} out of geometry", moved, inside);
        return;
    }

    // Stuck probes get their unused row now and are not traced again
    m_insideCount = 0;
    for (int index = 0; index < m_probeCount; index++)
    {
        if (m_probeFlags[index] & ProbeInside)
        {
            m_probeOffsets[index].w = 0.0f;
            WriteUnusedRow(context, index);
            m_insideCount++;
        }
    }
    ComputeCellSides(context);
    Logger::Info("GI volume relocation: {} probes moved away from surfaces, {} out of geometry, {} unused ({} of {} probes are baked)",
        moved, inside, m_insideCount, m_probeCount - m_insideCount, m_probeCount);
}

void IrradianceVolumeManager::ComputeCellSides(ID3D11DeviceContext* context)
{
    ProfileFunction
    const auto start = std::chrono::steady_clock::now();
    const auto usable = [&](uint32_t probe) { return !(m_probeFlags[probe] & ProbeInside); };

    // Per cell, its corners grouped by what sees what in a straight line. Cells that no geometry comes near (with
    // room for the probes' offsets) are one group without testing
    std::vector<std::array<uint8_t, 8>> groups(m_cells.size());
    std::vector<uint8_t> split(m_cells.size(), 0);
    std::for_each(std::execution::par, m_cells.begin(), m_cells.end(), [&](const GpuCell& cell)
    {
        const size_t index = &cell - m_cells.data();
        const float size = m_spacing * static_cast<float>(1 << cell.Level);
        const Math::Vector3 low = GetGridPosition(cell.Probes[0]) - Math::Vector3(size, size, size) * 0.5f;
        if (!m_scene.OverlapsBox(low, low + Math::Vector3(size, size, size) * 2.0f))
        {
            return;
        }
        Math::Vector3 corners[8];
        bool use[8];
        for (int corner = 0; corner < 8; corner++)
        {
            corners[corner] = GetProbePosition(cell.Probes[corner]);
            use[corner] = usable(cell.Probes[corner]);
        }
        uint8_t links[8] = {};
        for (int a = 0; a < 8; a++)
        {
            for (int b = a + 1; b < 8; b++)
            {
                if (use[a] && use[b] && !m_scene.IsSegmentBlocked(corners[a], corners[b]))
                {
                    links[a] |= static_cast<uint8_t>(1u << b);
                    links[b] |= static_cast<uint8_t>(1u << a);
                }
            }
        }
        std::array<uint8_t, 8>& group = groups[index];
        group.fill(0);
        int count = 0;
        for (int corner = 0; corner < 8; corner++)
        {
            if (group[corner] != 0 || !use[corner])
            {
                continue;
            }
            // Flood fill through the links
            uint8_t members = static_cast<uint8_t>(1u << corner);
            for (bool grown = true; grown;)
            {
                grown = false;
                for (int a = 0; a < 8; a++)
                {
                    if ((members & (1u << a)) && (links[a] & ~members))
                    {
                        members |= links[a];
                        grown = true;
                    }
                }
            }
            for (int member = 0; member < 8; member++)
            {
                if (members & (1u << member))
                {
                    group[member] = members;
                }
            }
            count++;
        }
        split[index] = count > 1 ? 1 : 0;
    });

    std::vector<size_t> splitCells;
    for (size_t index = 0; index < m_cells.size(); index++)
    {
        m_cells[index].SideBlock = NoSides;
        if (split[index])
        {
            m_cells[index].SideBlock = static_cast<uint32_t>(splitCells.size());
            splitCells.push_back(index);
        }
    }
    m_sides.assign(splitCells.size() * SideBlockBytes, 0xFF);

    // Each voxel of a split cell takes the group of the nearest corner it sees. A voxel whose center is in geometry
    // looks from points around it instead, it is smaller than the walls it has to tell apart so its open part is on
    // one side. 0 if nothing sees it, the shader then looks a voxel further along the surface normal
    const int resolution = SideResolution;
    std::for_each(std::execution::par, splitCells.begin(), splitCells.end(), [&](size_t index)
    {
        const GpuCell& cell = m_cells[index];
        const std::array<uint8_t, 8>& group = groups[index];
        Math::Vector3 corners[8];
        int order[8];
        int used = 0;
        for (int corner = 0; corner < 8; corner++)
        {
            corners[corner] = GetProbePosition(cell.Probes[corner]);
            if (group[corner] != 0)
            {
                order[used++] = corner;
            }
        }
        const auto side = [&](const Math::Vector3& point) -> uint8_t
        {
            std::sort(order, order + used, [&](int a, int b) { return (corners[a] - point).LengthSquared() < (corners[b] - point).LengthSquared(); });
            for (int i = 0; i < used; i++)
            {
                if (!m_scene.IsSegmentBlocked(point, corners[order[i]]))
                {
                    return group[order[i]];
                }
            }
            return 0;
        };
        const float voxel = m_spacing * static_cast<float>(1 << cell.Level) / resolution;
        const Math::Vector3 low = GetGridPosition(cell.Probes[0]);
        uint8_t* block = m_sides.data() + static_cast<size_t>(cell.SideBlock) * SideBlockBytes;
        for (int z = 0; z < resolution; z++)
        {
            for (int y = 0; y < resolution; y++)
            {
                for (int x = 0; x < resolution; x++)
                {
                    const Math::Vector3 center = low + Math::Vector3(x + 0.5f, y + 0.5f, z + 0.5f) * voxel;
                    uint8_t mask = side(center);
                    if (mask == 0)
                    {
                        const float h = voxel * 0.375f;
                        for (int k = 0; k < 8; k++)
                        {
                            mask |= side(center + Math::Vector3(k & 1 ? h : -h, k & 2 ? h : -h, k & 4 ? h : -h));
                        }
                    }
                    block[x + resolution * (y + resolution * z)] = mask;
                }
            }
        }
    });
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    UploadCells(device.Get());
    Logger::Info("GI volume: {} of {} cells split by geometry, took {:.2f} s", splitCells.size(), m_cells.size(),
        std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count());
}

void IrradianceVolumeManager::StitchHangingProbes(ID3D11DeviceContext* context)
{
    ProfileFunction
    if (m_hangingProbes.empty())
    {
        return;
    }
    std::vector<uint8_t> rows;
    if (!ReadRows(context, GetTexture(m_irradianceSRV.Get()).Get(), m_probeRows, 8, rows))
    {
        Logger::Error("Could not read the GI volume back, the light can step where the probe spacing changes");
        return;
    }
    using namespace DirectX::PackedVector;
    HALF* texels = reinterpret_cast<HALF*>(rows.data());
    const auto value = [&](int probe, int side, int channel) -> HALF& { return texels[(static_cast<size_t>(probe) * IrradianceTexels + side) * 4 + channel]; };
    int stitched = 0;
    for (const auto& [probe, cellIndex] : m_hangingProbes)
    {
        if (m_probeOffsets[probe].w < 0.5f)
        {
            continue;
        }
        const GpuCell& cell = m_cells[cellIndex];
        const std::array<int32_t, 3>& origin = m_probeCoords[cell.Probes[0]];
        const std::array<int32_t, 3>& c = m_probeCoords[probe];
        const float size = static_cast<float>(1 << cell.Level);
        const float alpha[3] = { (c[0] - origin[0]) / size, (c[1] - origin[1]) / size, (c[2] - origin[2]) / size };
        // Trilinear like the shader, in its square root space, over the larger cell's used corners
        float sums[6][3] = {};
        float total = 0.0f;
        for (int corner = 0; corner < 8; corner++)
        {
            const float weight = (corner & 1 ? alpha[0] : 1.0f - alpha[0]) * (corner & 2 ? alpha[1] : 1.0f - alpha[1]) * (corner & 4 ? alpha[2] : 1.0f - alpha[2]);
            const int source = static_cast<int>(cell.Probes[corner]);
            if (weight <= 0.000001f || m_probeOffsets[source].w < 0.5f)
            {
                continue;
            }
            for (int side = 0; side < 6; side++)
            {
                for (int channel = 0; channel < 3; channel++)
                {
                    sums[side][channel] += std::sqrt(std::max(XMConvertHalfToFloat(value(source, side, channel)), 0.0f)) * weight;
                }
            }
            total += weight;
        }
        if (total <= 0.0f)
        {
            continue;
        }
        for (int side = 0; side < 6; side++)
        {
            for (int channel = 0; channel < 3; channel++)
            {
                const float root = sums[side][channel] / total;
                value(probe, side, channel) = XMConvertFloatToHalf(root * root);
            }
        }
        stitched++;
    }
    const UINT rowPitch = IrradianceTexels * ProbesPerRow * 8;
    const D3D11_BOX box{ 0, 0, 0, IrradianceTexels * ProbesPerRow, m_probeRows, 1 };
    context->UpdateSubresource(GetTexture(m_irradianceSRV.Get()).Get(), 0, &box, rows.data(), rowPitch, 0);
    Logger::Info("GI volume: {} probes on the faces of larger cells stitched to them", stitched);
}

void IrradianceVolumeManager::WriteUnusedRow(ID3D11DeviceContext* context, int index)
{
    using namespace DirectX::PackedVector;
    HALF row[7 * 4] = {};
    const Math::Vector4& offset = m_probeOffsets[index];
    row[24] = XMConvertFloatToHalf(offset.x);
    row[25] = XMConvertFloatToHalf(offset.y);
    row[26] = XMConvertFloatToHalf(offset.z);
    const UINT x = static_cast<UINT>(index % ProbesPerRow) * IrradianceTexels;
    const UINT y = static_cast<UINT>(index / ProbesPerRow);
    const D3D11_BOX box{ x, y, 0, x + IrradianceTexels, y + 1, 1 };
    context->UpdateSubresource(GetTexture(m_irradianceSRV.Get()).Get(), 0, &box, row, sizeof(row), 0);
}

bool IrradianceVolumeManager::GetBox(Math::Vector3& min, Math::Vector3& max) const
{
    if (!m_volume)
    {
        return false;
    }
    min = m_volume->Position - m_volume->Extents;
    max = m_volume->Position + m_volume->Extents;
    return true;
}

void IrradianceVolumeManager::ReadDebugProbes(ID3D11DeviceContext* context)
{
    ProfileFunction
    std::vector<uint8_t> rows;
    if (m_probeCount == 0 || !ReadRows(context, GetTexture(m_irradianceSRV.Get()).Get(), m_probeRows, 8, rows))
    {
        m_debugProbes.clear();
        return;
    }
    using namespace DirectX::PackedVector;
    m_debugProbes.resize(m_probeCount);
    const bool rowsValid = m_hasData;
    for (int index = 0; index < m_probeCount; index++)
    {
        const HALF* row = reinterpret_cast<const HALF*>(rows.data() + static_cast<size_t>(index) * IrradianceTexels * 8);
        DebugProbe& probe = m_debugProbes[index];
        probe.Position = GetProbePosition(index);
        probe.GridPosition = GetGridPosition(index);
        probe.Level = index < static_cast<int>(m_probeMinLevels.size()) ? m_probeMinLevels[index] : 0;
        for (int side = 0; side < 6; side++)
        {
            probe.Irradiance[side] = Math::Vector3(XMConvertHalfToFloat(row[side * 4]), XMConvertHalfToFloat(row[side * 4 + 1]), XMConvertHalfToFloat(row[side * 4 + 2]));
        }
        if (m_probeOffsets[index].w < 0.5f || (rowsValid && XMConvertHalfToFloat(row[27]) < 0.5f))
        {
            probe.State = ProbeState::Inside;
        }
        else
        {
            probe.State = rowsValid ? ProbeState::Used : ProbeState::NotBaked;
        }
    }
}

void IrradianceVolumeManager::FinishJob(ID3D11DeviceContext* context, const BakeJob& job)
{
    if (job.Probes.empty() && !job.EndsPass)
    {
        return;
    }
    m_nextProbe = job.NextProbe;
    m_debugDirty = true;
    if (job.EndsPass)
    {
        m_nextProbe = 0;
        if (job.Relocation)
        {
            MoveProbes(context, m_pass == RelocationPasses - 1);
        }
        else
        {
            // Before the next bounce reads the volume
            StitchHangingProbes(context);
        }
        m_pass++;
        // The first bounce is complete, from now on the volume lights the scene
        if (m_pass > RelocationPasses)
        {
            m_hasData = true;
            m_display = DisplayData{};
        }
        if (m_pass >= RelocationPasses + Bounces)
        {
            m_bakeFinished = true;
            m_scene.Release();
            Logger::Info("GI volume baked in {:.1f} s ({} probes)", std::chrono::duration<float>(std::chrono::steady_clock::now() - m_bakeStart).count(), m_probeCount);
            // A scene that was never saved gets its file when it is
            const std::filesystem::path path = GetBakedDataPath();
            std::error_code error;
            if (m_useBakedFiles && std::filesystem::exists(path.parent_path() / (IOManager::CurrentSceneName + ".json"), error) && SaveBakedData(context, path))
            {
                m_dataPath = path;
            }
        }
    }
}

std::filesystem::path IrradianceVolumeManager::GetBakedDataPath()
{
    return IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder / (IOManager::CurrentSceneName + ".gi");
}

bool IrradianceVolumeManager::SaveBakedData(ID3D11DeviceContext* context, const std::filesystem::path& path)
{
    ProfileFunction
    if (!m_hasData || m_probeCount == 0)
    {
        return false;
    }
    std::vector<uint8_t> irradiance;
    std::vector<uint8_t> distances;
    if (!ReadRows(context, GetTexture(m_irradianceSRV.Get()).Get(), m_probeRows, 8, irradiance) ||
        !ReadRows(context, GetTexture(m_distanceSRV.Get()).Get(), m_probeRows * DepthTileSize, 4, distances))
    {
        Logger::Error("Could not read the GI volume back to save it to {}", path.string());
        return false;
    }

    BakedDataHeader header;
    header.Position[0] = m_bakedPosition.x;
    header.Position[1] = m_bakedPosition.y;
    header.Position[2] = m_bakedPosition.z;
    header.Extents[0] = m_bakedExtents.x;
    header.Extents[1] = m_bakedExtents.y;
    header.Extents[2] = m_bakedExtents.z;
    header.RequestedSpacing = m_bakedSpacing;
    header.DetailDistance = m_bakedDetailDistance;
    header.RaysPerProbe = m_raysPerProbe;
    header.Origin[0] = m_origin.x;
    header.Origin[1] = m_origin.y;
    header.Origin[2] = m_origin.z;
    header.Spacing = m_spacing;
    header.Level = m_level;
    for (int axis = 0; axis < 3; axis++)
    {
        header.ChunkCounts[axis] = m_chunkCounts[axis];
    }
    header.ProbeCount = static_cast<uint32_t>(m_probeCount);
    header.CellCount = static_cast<uint32_t>(m_cells.size());
    header.EntryCount = static_cast<uint32_t>(m_entries.size());
    header.SideBlocks = static_cast<uint32_t>(m_sides.size() / SideBlockBytes);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(&header), sizeof(header));
    WriteVector(file, m_probeCoords);
    WriteVector(file, m_probeOffsets);
    WriteVector(file, m_cells);
    WriteVector(file, m_chunks);
    WriteVector(file, m_entries);
    WriteVector(file, m_sides);
    WriteVector(file, irradiance);
    WriteVector(file, distances);
    if (!file)
    {
        Logger::Error("Could not write the GI volume to {}", path.string());
        return false;
    }
    Logger::Info("GI volume saved to {}", path.string());
    return true;
}

bool IrradianceVolumeManager::LoadBakedData(ID3D11DeviceContext* context, const std::filesystem::path& path)
{
    ProfileFunction
    std::ifstream file(path, std::ios::binary);
    if (!file || !m_volume)
    {
        return false;
    }
    BakedDataHeader header;
    const BakedDataHeader expected;
    file.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!file || memcmp(header.Magic, expected.Magic, 4) != 0 || header.Version != expected.Version ||
        header.DepthTileSize != expected.DepthTileSize)
    {
        Logger::Warning("{} is not GI volume data of this version, baking again", path.string());
        return false;
    }
    // Baked for another box, spacing, detail distance or ray count
    const Math::Vector3 position(header.Position[0], header.Position[1], header.Position[2]);
    const Math::Vector3 extents(header.Extents[0], header.Extents[1], header.Extents[2]);
    if (header.RaysPerProbe != m_raysPerProbe || (position - m_volume->Position).LengthSquared() > 0.000001f ||
        (extents - m_volume->Extents).LengthSquared() > 0.000001f || header.RequestedSpacing != m_volume->Spacing ||
        header.DetailDistance != m_volume->DetailDistance)
    {
        Logger::Info("{} was baked for another GI volume, baking again", path.string());
        return false;
    }
    const long long chunkCount = static_cast<long long>(header.ChunkCounts[0]) * header.ChunkCounts[1] * header.ChunkCounts[2];
    if (header.ProbeCount == 0 || header.ProbeCount > static_cast<uint32_t>(MaxProbes) || header.Level < 0 || header.Level > MaxLevel ||
        header.ChunkCounts[0] <= 0 || header.ChunkCounts[1] <= 0 || header.ChunkCounts[2] <= 0 || chunkCount > (1 << 24) ||
        header.CellCount == 0 || header.CellCount > (1u << 24) || header.EntryCount > (1u << 28) || !(header.Spacing > 0.0f))
    {
        Logger::Warning("{} holds a broken GI volume, baking again", path.string());
        return false;
    }

    const unsigned int rows = (header.ProbeCount + ProbesPerRow - 1) / ProbesPerRow;
    std::vector<std::array<int32_t, 3>> coords;
    std::vector<Math::Vector4> offsets;
    std::vector<GpuCell> cells;
    std::vector<std::array<uint32_t, 2>> chunks;
    std::vector<uint32_t> entries;
    std::vector<uint8_t> sides;
    std::vector<uint8_t> irradiance;
    std::vector<uint8_t> distances;
    ReadVector(file, coords, header.ProbeCount);
    ReadVector(file, offsets, header.ProbeCount);
    ReadVector(file, cells, header.CellCount);
    ReadVector(file, chunks, static_cast<size_t>(chunkCount));
    ReadVector(file, entries, header.EntryCount);
    ReadVector(file, sides, static_cast<size_t>(header.SideBlocks) * SideBlockBytes);
    ReadVector(file, irradiance, static_cast<size_t>(rows) * IrradianceTexels * ProbesPerRow * 8);
    ReadVector(file, distances, static_cast<size_t>(rows) * DepthTileSize * TilesPerRow * DepthTileSize * 4);
    if (!file)
    {
        Logger::Warning("{} is cut short, baking the GI volume again", path.string());
        return false;
    }
    // Every index must stay inside its table, the shader doesn't check
    bool valid = true;
    for (const GpuCell& cell : cells)
    {
        valid = valid && static_cast<int>(cell.Level) <= header.Level && (cell.SideBlock == NoSides || cell.SideBlock < header.SideBlocks);
        for (uint32_t probe : cell.Probes)
        {
            valid = valid && probe < header.ProbeCount;
        }
    }
    for (const std::array<uint32_t, 2>& chunk : chunks)
    {
        valid = valid && static_cast<int>(chunk[1]) <= header.Level && static_cast<uint64_t>(chunk[0]) + (1ull << (3 * chunk[1])) <= header.EntryCount;
    }
    for (uint32_t entry : entries)
    {
        valid = valid && entry < header.CellCount;
    }
    if (!valid)
    {
        Logger::Warning("{} holds a broken GI volume, baking again", path.string());
        return false;
    }

    m_origin = Math::Vector3(header.Origin[0], header.Origin[1], header.Origin[2]);
    m_spacing = header.Spacing;
    m_level = header.Level;
    for (int axis = 0; axis < 3; axis++)
    {
        m_chunkCounts[axis] = header.ChunkCounts[axis];
    }
    m_probeCount = static_cast<int>(header.ProbeCount);
    m_probeCoords = std::move(coords);
    m_probeOffsets = std::move(offsets);
    m_cells = std::move(cells);
    m_chunks = std::move(chunks);
    m_entries = std::move(entries);
    m_sides = std::move(sides);
    ComputeProbeLevels();
    m_probeFlags.assign(m_probeCount, 0);
    for (int probe = 0; probe < m_probeCount; probe++)
    {
        if (m_probeOffsets[probe].w < 0.5f)
        {
            m_probeFlags[probe] = ProbeInside;
        }
    }

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    CreateProbeResources(device.Get());
    UploadCells(device.Get());
    const D3D11_BOX irradianceBox{ 0, 0, 0, IrradianceTexels * ProbesPerRow, m_probeRows, 1 };
    context->UpdateSubresource(GetTexture(m_irradianceSRV.Get()).Get(), 0, &irradianceBox, irradiance.data(), IrradianceTexels * ProbesPerRow * 8, 0);
    const D3D11_BOX distanceBox{ 0, 0, 0, TilesPerRow * DepthTileSize, m_probeRows * DepthTileSize, 1 };
    context->UpdateSubresource(GetTexture(m_distanceSRV.Get()).Get(), 0, &distanceBox, distances.data(), TilesPerRow * DepthTileSize * 4, 0);

    m_bakedPosition = position;
    m_bakedExtents = extents;
    m_bakedSpacing = header.RequestedSpacing;
    m_bakedDetailDistance = header.DetailDistance;
    m_insideCount = static_cast<int>(std::count_if(m_probeOffsets.begin(), m_probeOffsets.end(), [](const Math::Vector4& offset) { return offset.w < 0.5f; }));
    m_hasData = true;
    m_display = DisplayData{};
    m_debugDirty = true;
    m_dataPath = path;
    Logger::Info("GI volume loaded from {} ({} probes in {} cells)", path.string(), m_probeCount, m_cells.size());
    return true;
}

Math::Vector3 IrradianceVolumeManager::GetMeanIrradiance(ID3D11DeviceContext* context)
{
    std::vector<uint8_t> rows;
    if (m_probeCount == 0 || !ReadRows(context, GetTexture(m_irradianceSRV.Get()).Get(), m_probeRows, 8, rows))
    {
        return Math::Vector3(0.0f, 0.0f, 0.0f);
    }
    using namespace DirectX::PackedVector;
    const HALF* texels = reinterpret_cast<const HALF*>(rows.data());
    double sum[3] = {};
    int used = 0;
    for (int probe = 0; probe < m_probeCount; probe++)
    {
        const HALF* row = texels + static_cast<size_t>(probe) * IrradianceTexels * 4;
        if (XMConvertHalfToFloat(row[27]) < 0.5f)
        {
            continue;
        }
        for (int side = 0; side < 6; side++)
        {
            for (int channel = 0; channel < 3; channel++)
            {
                sum[channel] += XMConvertHalfToFloat(row[side * 4 + channel]);
            }
        }
        used++;
    }
    const double count = std::max(used * 6, 1);
    return Math::Vector3(static_cast<float>(sum[0] / count), static_cast<float>(sum[1] / count), static_cast<float>(sum[2] / count));
}

bool IrradianceVolumeManager::ConsumeBakeFinished()
{
    const bool finished = m_bakeFinished;
    m_bakeFinished = false;
    return finished;
}

float IrradianceVolumeManager::GetBakeProgress() const
{
    if (!IsBaking() || m_probeCount == 0)
    {
        return 1.0f;
    }
    return (static_cast<float>(m_pass) + static_cast<float>(m_nextProbe) / static_cast<float>(m_probeCount)) / static_cast<float>(RelocationPasses + Bounces);
}

IrradianceVolumeManager::ShaderData IrradianceVolumeManager::GetShaderData() const
{
    ShaderData data;
    if (UsesDisplay())
    {
        data = m_display.Data;
    }
    else
    {
        data.Origin = Math::Vector4(m_origin, m_spacing);
        data.Counts = Math::Vector4(static_cast<float>(m_chunkCounts[0]), static_cast<float>(m_chunkCounts[1]), static_cast<float>(m_chunkCounts[2]),
            m_volume && m_hasData ? 1.0f : 0.0f);
        data.Settings = Math::Vector4(m_volume ? m_volume->Intensity : 1.0f, m_sides.empty() ? 0.0f : static_cast<float>(SideResolution),
            static_cast<float>(1 << m_level), 0.0f);
    }
    if (m_volume)
    {
        data.Settings.x = m_volume->Intensity;
        data.BoxMin = Math::Vector4(m_volume->Position - m_volume->Extents, 0.0f);
        data.BoxMax = Math::Vector4(m_volume->Position + m_volume->Extents, 0.0f);
    }
    return data;
}
