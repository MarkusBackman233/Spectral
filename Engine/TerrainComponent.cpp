#include "TerrainComponent.h"

#include "iRender.h"
#include "Mesh.h"
#include "GameObject.h"
#include "IOManager.h"
#include "Texture.h"
#include "ResourceManager.h"
#include "DefaultMaterial.h"
#include "Shader.h"
#include "Model.h"
#include "RenderManager.h"
#include "PhysXManager.h"
#include "MathFunctions.h"
#include "Logger.h"
#include "ObjectManager.h"
#include "CharacterControllerComponent.h"
#include "TerrainRenderer.h"
#include "MeshSimplifier.h"
#include "PerspectiveCamera.h"
#include <algorithm>
#include <fstream>
#include <random>
#include <cmath>
#include <execution>
#include <numeric>
#include <unordered_map>

namespace fs = std::filesystem;

// ======================================================================================================================
// TerrainRect

void TerrainRect::Add(const TerrainRect& other)
{
    if (other.IsEmpty())
    {
        return;
    }
    if (IsEmpty())
    {
        *this = other;
        return;
    }
    X0 = std::min(X0, other.X0);
    Z0 = std::min(Z0, other.Z0);
    X1 = std::max(X1, other.X1);
    Z1 = std::max(Z1, other.Z1);
}

TerrainRect TerrainRect::Clamped(int width, int height) const
{
    TerrainRect r{ std::max(X0, 0), std::max(Z0, 0), std::min(X1, width), std::min(Z1, height) };
    if (r.IsEmpty())
    {
        return TerrainRect();
    }
    return r;
}

// ======================================================================================================================
// TerrainData: maps and sampling

namespace
{
    std::map<std::wstring, std::weak_ptr<TerrainData>>& Registry()
    {
        static std::map<std::wstring, std::weak_ptr<TerrainData>> registry;
        return registry;
    }

    std::wstring RegistryKey(const fs::path& file)
    {
        std::wstring key = file.lexically_normal().generic_wstring();
        for (wchar_t& c : key)
        {
            c = static_cast<wchar_t>(towlower(c));
        }
        return key;
    }

    int16_t ToSnorm16(float value)
    {
        const float scaled = std::clamp(value, -1.0f, 1.0f) * 32767.0f;
        return static_cast<int16_t>(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    }

    // Rows [begin, end) of a large rectangle in parallel, small ones (brush strokes) on this thread
    template<typename Function>
    void ForEachRow(int begin, int end, size_t work, const Function& function)
    {
        if (work < 65536)
        {
            for (int row = begin; row < end; row++)
            {
                function(row);
            }
            return;
        }
        std::vector<int> rows(std::max(end - begin, 0));
        std::iota(rows.begin(), rows.end(), begin);
        std::for_each(std::execution::par, rows.begin(), rows.end(), function);
    }
}

TerrainData::~TerrainData()
{
}

void TerrainData::Create(int resolution, float cellSize, float height)
{
    Resolution = std::max(resolution, PatchQuads);
    // The LOD patches and grass tiles need whole multiples
    Resolution = (Resolution + PatchQuads - 1) / PatchQuads * PatchQuads;
    CellSize = std::max(cellSize, 0.05f);
    const size_t vertices = static_cast<size_t>(VertexCount()) * VertexCount();
    const size_t cells = static_cast<size_t>(Resolution) * Resolution;
    Heights.assign(vertices, height);
    Splat[0].assign(cells, 0x000000FFu); // All of layer 0
    Splat[1].assign(cells, 0u);
    Holes.assign(cells, 0);
    Grass.assign(cells, 0u);
    Details.clear();
    ChunkPhysicsVersion.clear();
    AllChanged();
}

float TerrainData::GetHeight(int x, int z) const
{
    x = std::clamp(x, 0, Resolution);
    z = std::clamp(z, 0, Resolution);
    return Heights[static_cast<size_t>(z) * VertexCount() + x];
}

float TerrainData::SampleHeight(float cellX, float cellZ) const
{
    if (!IsValid())
    {
        return 0.0f;
    }
    cellX = std::clamp(cellX, 0.0f, static_cast<float>(Resolution));
    cellZ = std::clamp(cellZ, 0.0f, static_cast<float>(Resolution));
    const int x = std::min(static_cast<int>(cellX), Resolution - 1);
    const int z = std::min(static_cast<int>(cellZ), Resolution - 1);
    const float fx = cellX - x;
    const float fz = cellZ - z;
    // The quad's diagonal goes from (x + 1, z) to (x, z + 1), like the drawn patches and PhysX's height fields
    const float h10 = GetHeight(x + 1, z);
    const float h01 = GetHeight(x, z + 1);
    if (fx + fz <= 1.0f)
    {
        const float h00 = GetHeight(x, z);
        return h00 + (h10 - h00) * fx + (h01 - h00) * fz;
    }
    const float h11 = GetHeight(x + 1, z + 1);
    return h11 + (h01 - h11) * (1.0f - fx) + (h10 - h11) * (1.0f - fz);
}

Math::Vector3 TerrainData::SampleNormal(float cellX, float cellZ) const
{
    if (!IsValid())
    {
        return Math::Vector3(0.0f, 1.0f, 0.0f);
    }
    const float e = 0.5f;
    const float left = SampleHeight(cellX - e, cellZ);
    const float right = SampleHeight(cellX + e, cellZ);
    const float down = SampleHeight(cellX, cellZ - e);
    const float up = SampleHeight(cellX, cellZ + e);
    Math::Vector3 normal((left - right) / (2.0f * e * CellSize), 1.0f, (down - up) / (2.0f * e * CellSize));
    return normal.GetNormal();
}

bool TerrainData::IsHole(float cellX, float cellZ) const
{
    if (!IsValid() || cellX < 0.0f || cellZ < 0.0f || cellX > Resolution || cellZ > Resolution)
    {
        return false;
    }
    const int x = std::min(static_cast<int>(cellX), Resolution - 1);
    const int z = std::min(static_cast<int>(cellZ), Resolution - 1);
    return Holes[static_cast<size_t>(z) * Resolution + x] != 0;
}

float TerrainData::GetLayerWeight(float cellX, float cellZ, int layer) const
{
    if (!IsValid() || layer < 0 || layer >= MaxLayers || cellX < 0.0f || cellZ < 0.0f || cellX > Resolution || cellZ > Resolution)
    {
        return 0.0f;
    }
    const int x = std::min(static_cast<int>(cellX), Resolution - 1);
    const int z = std::min(static_cast<int>(cellZ), Resolution - 1);
    const uint32_t packed = Splat[layer / 4][static_cast<size_t>(z) * Resolution + x];
    return ((packed >> ((layer % 4) * 8)) & 0xFF) / 255.0f;
}

namespace
{
    // Ports of the shader library's Hash22 and GradientNoise (Shader.cpp), for TerrainData::PaintCell
    float Frac(float v)
    {
        return v - std::floor(v);
    }

    Math::Vector2 PaintHash22(float px, float py)
    {
        float x = Frac(px * 0.1031f), y = Frac(py * 0.1030f), z = Frac(px * 0.0973f);
        const float d = x * (y + 33.33f) + y * (z + 33.33f) + z * (x + 33.33f);
        x += d;
        y += d;
        z += d;
        return Math::Vector2(Frac((x + y) * z), Frac((x + z) * y));
    }

    float PaintGradientNoise(float px, float py)
    {
        const float ix = std::floor(px), iy = std::floor(py);
        const float fx = px - ix, fy = py - iy;
        const float ux = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
        const float uy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
        float n[4];
        for (int k = 0; k < 4; k++)
        {
            const float ox = static_cast<float>(k & 1), oy = static_cast<float>(k >> 1);
            const Math::Vector2 h = PaintHash22(ix + ox, iy + oy);
            float gx = h.x * 2.0f - 1.0f + 1e-6f, gy = h.y * 2.0f - 1.0f + 1e-6f;
            const float length = std::sqrt(gx * gx + gy * gy);
            gx /= length;
            gy /= length;
            n[k] = gx * (fx - ox) + gy * (fy - oy);
        }
        const float a = n[0] + (n[1] - n[0]) * ux;
        const float b = n[2] + (n[3] - n[2]) * ux;
        return (a + (b - a) * uy) * 0.7071f + 0.5f;
    }
}

void TerrainData::PaintCell(float& cellX, float& cellZ)
{
    const float px = cellX * 0.55f, pz = cellZ * 0.55f;
    const float moveX = (PaintGradientNoise(px, pz) - 0.5f) * 3.0f;
    const float moveZ = (PaintGradientNoise(px + 17.31f, pz + 5.83f) - 0.5f) * 3.0f;
    cellX += moveX;
    cellZ += moveZ;
}

float TerrainData::GetDrawnLayerWeight(float cellX, float cellZ, int layer) const
{
    if (!IsValid() || layer < 0 || layer >= MaxLayers || cellX < 0.0f || cellZ < 0.0f || cellX > Resolution || cellZ > Resolution)
    {
        return 0.0f;
    }
    PaintCell(cellX, cellZ);
    // Bilinear between texel centers with clamped edges, like the GPU's ClampSampler
    const float sx = std::clamp(cellX - 0.5f, 0.0f, static_cast<float>(Resolution - 1));
    const float sz = std::clamp(cellZ - 0.5f, 0.0f, static_cast<float>(Resolution - 1));
    const int x0 = static_cast<int>(sx), z0 = static_cast<int>(sz);
    const int x1 = std::min(x0 + 1, Resolution - 1), z1 = std::min(z0 + 1, Resolution - 1);
    const float tx = sx - x0, tz = sz - z0;
    auto at = [&](int x, int z)
    {
        return static_cast<float>((Splat[layer / 4][static_cast<size_t>(z) * Resolution + x] >> ((layer % 4) * 8)) & 0xFF);
    };
    const float top = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * tx;
    const float bottom = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * tx;
    return (top + (bottom - top) * tz) / 255.0f;
}

float TerrainData::GetGrassDensity(float cellX, float cellZ, int grassType) const
{
    if (!IsValid() || grassType < 0 || grassType >= MaxGrassTypes || cellX < 0.0f || cellZ < 0.0f || cellX > Resolution || cellZ > Resolution)
    {
        return 0.0f;
    }
    const int x = std::min(static_cast<int>(cellX), Resolution - 1);
    const int z = std::min(static_cast<int>(cellZ), Resolution - 1);
    return ((Grass[static_cast<size_t>(z) * Resolution + x] >> (grassType * 8)) & 0xFF) / 255.0f;
}

int TerrainData::GetDominantLayer(float cellX, float cellZ) const
{
    if (!IsValid() || cellX < 0.0f || cellZ < 0.0f || cellX > Resolution || cellZ > Resolution)
    {
        return -1;
    }
    int best = 0;
    float bestWeight = -1.0f;
    for (int layer = 0; layer < MaxLayers; layer++)
    {
        const float weight = GetLayerWeight(cellX, cellZ, layer);
        if (weight > bestWeight)
        {
            bestWeight = weight;
            best = layer;
        }
    }
    return best;
}

void TerrainData::GetHeightRange(float& minHeight, float& maxHeight) const
{
    if (m_nodeBounds.empty())
    {
        minHeight = maxHeight = 0.0f;
        return;
    }
    const Math::Vector2 root = m_nodeBounds.back().front();
    minHeight = root.x;
    maxHeight = root.y;
    for (const Math::Vector2& bounds : m_nodeBounds.back())
    {
        minHeight = std::min(minHeight, bounds.x);
        maxHeight = std::max(maxHeight, bounds.y);
    }
}

uint32_t TerrainData::PackNormal(const Math::Vector3& normal)
{
    const uint16_t x = static_cast<uint16_t>(ToSnorm16(normal.x));
    const uint16_t z = static_cast<uint16_t>(ToSnorm16(normal.z));
    return static_cast<uint32_t>(x) | (static_cast<uint32_t>(z) << 16);
}

// ======================================================================================================================
// TerrainData: caches derived from the maps

void TerrainData::BuildCaches()
{
    const int vertices = VertexCount();
    m_normals.assign(static_cast<size_t>(vertices) * vertices, PackNormal(Math::Vector3(0.0f, 1.0f, 0.0f)));

    m_nodeBounds.clear();
    int nodes = (Resolution + PatchQuads - 1) / PatchQuads;
    while (true)
    {
        m_nodeBounds.emplace_back(static_cast<size_t>(nodes) * nodes, Math::Vector2(0.0f, 0.0f));
        if (nodes <= 1)
        {
            break;
        }
        nodes = (nodes + 1) / 2;
    }

    m_nodeEmpty.clear();
    for (const auto& level : m_nodeBounds)
    {
        m_nodeEmpty.emplace_back(level.size(), 0);
    }
    UpdateNodeEmpty(TerrainRect{ 0, 0, Resolution, Resolution });

    m_grassTilesPerSide = (Resolution + GrassTileCells - 1) / GrassTileCells;
    m_grassTileMax.assign(static_cast<size_t>(m_grassTilesPerSide) * m_grassTilesPerSide, {});

    // Bumped, not reset: a component compares them with the versions it built its collision from
    const int chunks = GetPhysicsChunksPerSide();
    const size_t chunkCount = static_cast<size_t>(chunks) * chunks;
    if (ChunkPhysicsVersion.size() == chunkCount)
    {
        for (unsigned int& version : ChunkPhysicsVersion)
        {
            version++;
        }
    }
    else
    {
        ChunkPhysicsVersion.assign(chunkCount, 1);
    }

    const TerrainRect all{ 0, 0, vertices, vertices };
    UpdateNormals(all);
    UpdateNodeBounds(all);
    UpdateGrassTiles({ 0, 0, Resolution, Resolution });
    CountHoles();
}

bool TerrainData::IsNodeEmpty(int level, int x, int z) const
{
    if (level < 0 || level >= static_cast<int>(m_nodeEmpty.size()))
    {
        return false;
    }
    const int side = GetNodesPerSide(level);
    if (x < 0 || z < 0 || x >= side || z >= side)
    {
        return true;
    }
    return m_nodeEmpty[level][static_cast<size_t>(z) * side + x] != 0;
}

void TerrainData::UpdateNodeEmpty(const TerrainRect& cells)
{
    if (m_nodeEmpty.empty() || Holes.size() != static_cast<size_t>(Resolution) * Resolution)
    {
        return;
    }
    const TerrainRect r = cells.Clamped(Resolution, Resolution);
    if (r.IsEmpty())
    {
        return;
    }
    // Level 0 nodes in the rectangle from the holes, the levels above from their children
    const int side0 = GetNodesPerSide(0);
    for (int nz = r.Z0 / PatchQuads; nz <= (r.Z1 - 1) / PatchQuads && nz < side0; nz++)
    {
        for (int nx = r.X0 / PatchQuads; nx <= (r.X1 - 1) / PatchQuads && nx < side0; nx++)
        {
            bool empty = true;
            for (int z = nz * PatchQuads; z < std::min((nz + 1) * PatchQuads, Resolution) && empty; z++)
            {
                const uint8_t* row = &Holes[static_cast<size_t>(z) * Resolution];
                for (int x = nx * PatchQuads; x < std::min((nx + 1) * PatchQuads, Resolution); x++)
                {
                    if (row[x] == 0)
                    {
                        empty = false;
                        break;
                    }
                }
            }
            m_nodeEmpty[0][static_cast<size_t>(nz) * side0 + nx] = empty ? 1 : 0;
        }
    }
    for (int level = 1; level < static_cast<int>(m_nodeEmpty.size()); level++)
    {
        const int side = GetNodesPerSide(level);
        const int below = GetNodesPerSide(level - 1);
        for (int nz = 0; nz < side; nz++)
        {
            for (int nx = 0; nx < side; nx++)
            {
                bool empty = true;
                for (int child = 0; child < 4 && empty; child++)
                {
                    const int cx = nx * 2 + (child & 1), cz = nz * 2 + (child >> 1);
                    if (cx < below && cz < below && !m_nodeEmpty[level - 1][static_cast<size_t>(cz) * below + cx])
                    {
                        empty = false;
                    }
                }
                m_nodeEmpty[level][static_cast<size_t>(nz) * side + nx] = empty ? 1 : 0;
            }
        }
    }
}

int TerrainData::GetNodesPerSide(int level) const
{
    if (level < 0 || level >= static_cast<int>(m_nodeBounds.size()))
    {
        return 0;
    }
    return static_cast<int>(std::lround(std::sqrt(static_cast<double>(m_nodeBounds[level].size()))));
}

Math::Vector2 TerrainData::GetNodeBounds(int level, int x, int z) const
{
    const int side = GetNodesPerSide(level);
    if (x < 0 || z < 0 || x >= side || z >= side)
    {
        return Math::Vector2(0.0f, 0.0f);
    }
    return m_nodeBounds[level][static_cast<size_t>(z) * side + x];
}

void TerrainData::UpdateNormals(const TerrainRect& vertices)
{
    const int count = VertexCount();
    const TerrainRect r = vertices.Clamped(count, count);
    ForEachRow(r.Z0, r.Z1, static_cast<size_t>(r.X1 - r.X0) * (r.Z1 - r.Z0), [&](int z)
    {
        for (int x = r.X0; x < r.X1; x++)
        {
            const float left = GetHeight(x - 1, z);
            const float right = GetHeight(x + 1, z);
            const float down = GetHeight(x, z - 1);
            const float up = GetHeight(x, z + 1);
            const float spanX = (x > 0 && x < Resolution ? 2.0f : 1.0f) * CellSize;
            const float spanZ = (z > 0 && z < Resolution ? 2.0f : 1.0f) * CellSize;
            Math::Vector3 normal((left - right) / spanX, 1.0f, (down - up) / spanZ);
            m_normals[static_cast<size_t>(z) * count + x] = PackNormal(normal.GetNormal());
        }
    });
}

void TerrainData::UpdateNodeBounds(const TerrainRect& vertices)
{
    if (m_nodeBounds.empty())
    {
        return;
    }
    const int count = VertexCount();
    const TerrainRect r = vertices.Clamped(count, count);
    if (r.IsEmpty())
    {
        return;
    }
    // Level 0: each node's vertices, the shared edge vertices count for both neighbours
    const int side0 = GetNodesPerSide(0);
    const int nx0 = std::max(0, (r.X0 - 1) / PatchQuads);
    const int nz0 = std::max(0, (r.Z0 - 1) / PatchQuads);
    const int nx1 = std::min(side0 - 1, (r.X1 - 1) / PatchQuads);
    const int nz1 = std::min(side0 - 1, (r.Z1 - 1) / PatchQuads);
    ForEachRow(nz0, nz1 + 1, static_cast<size_t>(r.X1 - r.X0) * (r.Z1 - r.Z0), [&](int nz)
    {
        for (int nx = nx0; nx <= nx1; nx++)
        {
            float low = FLT_MAX;
            float high = -FLT_MAX;
            const int x1 = std::min((nx + 1) * PatchQuads, Resolution);
            const int z1 = std::min((nz + 1) * PatchQuads, Resolution);
            for (int z = nz * PatchQuads; z <= z1; z++)
            {
                const float* row = &Heights[static_cast<size_t>(z) * count];
                for (int x = nx * PatchQuads; x <= x1; x++)
                {
                    low = std::min(low, row[x]);
                    high = std::max(high, row[x]);
                }
            }
            m_nodeBounds[0][static_cast<size_t>(nz) * side0 + nx] = Math::Vector2(low, high);
        }
    });
    // Parents from their children
    int px0 = nx0, pz0 = nz0, px1 = nx1, pz1 = nz1;
    for (size_t level = 1; level < m_nodeBounds.size(); level++)
    {
        const int childSide = GetNodesPerSide(static_cast<int>(level) - 1);
        const int side = GetNodesPerSide(static_cast<int>(level));
        px0 /= 2; pz0 /= 2; px1 /= 2; pz1 /= 2;
        for (int nz = pz0; nz <= pz1; nz++)
        {
            for (int nx = px0; nx <= px1; nx++)
            {
                float low = FLT_MAX;
                float high = -FLT_MAX;
                for (int c = 0; c < 4; c++)
                {
                    const int cx = nx * 2 + (c & 1);
                    const int cz = nz * 2 + (c >> 1);
                    if (cx < childSide && cz < childSide)
                    {
                        const Math::Vector2 child = m_nodeBounds[level - 1][static_cast<size_t>(cz) * childSide + cx];
                        low = std::min(low, child.x);
                        high = std::max(high, child.y);
                    }
                }
                m_nodeBounds[level][static_cast<size_t>(nz) * side + nx] = Math::Vector2(low, high);
            }
        }
    }
}

void TerrainData::UpdateGrassTiles(const TerrainRect& cells)
{
    const TerrainRect r = cells.Clamped(Resolution, Resolution);
    if (r.IsEmpty() || m_grassTilesPerSide == 0)
    {
        return;
    }
    // Tiles count the cells around them too (GrassTileBorder): grass from a cell just past a tile's edge reaches into it.
    // Counting only the tile's own cells skipped the neighbour, which cut painted patches off in straight lines
    const int last = m_grassTilesPerSide - 1;
    const int tx0 = std::max(r.X0 - GrassTileBorder, 0) / GrassTileCells;
    const int tz0 = std::max(r.Z0 - GrassTileBorder, 0) / GrassTileCells;
    const int tx1 = std::min((r.X1 - 1 + GrassTileBorder) / GrassTileCells, last);
    const int tz1 = std::min((r.Z1 - 1 + GrassTileBorder) / GrassTileCells, last);
    ForEachRow(tz0, tz1 + 1, static_cast<size_t>(r.X1 - r.X0) * (r.Z1 - r.Z0), [&](int tz)
    {
        for (int tx = tx0; tx <= tx1; tx++)
        {
            std::array<uint8_t, 12> highest{};
            const int x0 = std::max(tx * GrassTileCells - GrassTileBorder, 0);
            const int z0 = std::max(tz * GrassTileCells - GrassTileBorder, 0);
            const int x1 = std::min((tx + 1) * GrassTileCells + GrassTileBorder, Resolution);
            const int z1 = std::min((tz + 1) * GrassTileCells + GrassTileBorder, Resolution);
            for (int z = z0; z < z1; z++)
            {
                for (int x = x0; x < x1; x++)
                {
                    const size_t i = static_cast<size_t>(z) * Resolution + x;
                    for (int c = 0; c < 4; c++)
                    {
                        highest[c] = std::max<uint8_t>(highest[c], static_cast<uint8_t>((Grass[i] >> (c * 8)) & 0xFF));
                        highest[4 + c] = std::max<uint8_t>(highest[4 + c], static_cast<uint8_t>((Splat[0][i] >> (c * 8)) & 0xFF));
                        highest[8 + c] = std::max<uint8_t>(highest[8 + c], static_cast<uint8_t>((Splat[1][i] >> (c * 8)) & 0xFF));
                    }
                }
            }
            m_grassTileMax[static_cast<size_t>(tz) * m_grassTilesPerSide + tx] = highest;
        }
    });
}

void TerrainData::CountHoles()
{
    m_holeCount = static_cast<int>(std::count_if(Holes.begin(), Holes.end(), [](uint8_t h) { return h != 0; }));
}

// ======================================================================================================================
// TerrainData: changes

void TerrainData::HeightsChanged(const TerrainRect& vertices)
{
    const int count = VertexCount();
    // A vertex's normal uses its neighbours' heights
    const TerrainRect r = vertices.Expanded(1).Clamped(count, count);
    if (r.IsEmpty())
    {
        return;
    }
    UpdateNormals(r);
    UpdateNodeBounds(r);
    m_dirtyHeights.Add(r);
    Dirty = true;
    Version++;
}

void TerrainData::PaintChanged(const TerrainRect& cells)
{
    const TerrainRect r = cells.Clamped(Resolution, Resolution);
    if (r.IsEmpty())
    {
        return;
    }
    UpdateGrassTiles(r);
    m_dirtySplat.Add(r);
    Dirty = true;
    Version++;
}

void TerrainData::HolesChanged(const TerrainRect& cells)
{
    const TerrainRect r = cells.Clamped(Resolution, Resolution);
    if (r.IsEmpty())
    {
        return;
    }
    CountHoles();
    UpdateNodeEmpty(r);
    m_dirtyHoles.Add(r);
    Dirty = true;
    Version++;
}

void TerrainData::GrassChanged(const TerrainRect& cells)
{
    const TerrainRect r = cells.Clamped(Resolution, Resolution);
    if (r.IsEmpty())
    {
        return;
    }
    UpdateGrassTiles(r);
    m_dirtyGrass.Add(r);
    Dirty = true;
    Version++;
}

void TerrainData::DetailsChanged()
{
    DetailVersion++;
    Dirty = true;
    Version++;
}

void TerrainData::PhysicsChanged(const TerrainRect& vertices)
{
    const int chunks = GetPhysicsChunksPerSide();
    const TerrainRect r = vertices.Clamped(VertexCount(), VertexCount());
    if (r.IsEmpty() || chunks == 0)
    {
        return;
    }
    // Chunks share their edge vertices
    const int cx0 = std::max(0, (r.X0 - 1) / PhysicsChunkCells);
    const int cz0 = std::max(0, (r.Z0 - 1) / PhysicsChunkCells);
    const int cx1 = std::min(chunks - 1, (r.X1 - 1) / PhysicsChunkCells);
    const int cz1 = std::min(chunks - 1, (r.Z1 - 1) / PhysicsChunkCells);
    for (int z = cz0; z <= cz1; z++)
    {
        for (int x = cx0; x <= cx1; x++)
        {
            ChunkPhysicsVersion[static_cast<size_t>(z) * chunks + x]++;
        }
    }
}

void TerrainData::AllChanged()
{
    // Every cache once (normals, LOD bounds, grass tiles, holes, collision versions), the GPU maps are created again
    BuildCaches();
    m_gpuCreated = false;
    m_dirtyHeights = m_dirtySplat = m_dirtyHoles = m_dirtyGrass = TerrainRect();
    DetailsChanged();
}

// ======================================================================================================================
// TerrainData: GPU

namespace
{
    void CreateMap(ID3D11Device* device, int width, int height, DXGI_FORMAT format, const void* data, UINT elementSize,
        Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& view)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA initial{};
        initial.pSysMem = data;
        initial.SysMemPitch = width * elementSize;
        texture.Reset();
        view.Reset();
        if (FAILED(device->CreateTexture2D(&desc, &initial, texture.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf())))
        {
            Logger::Error("Terrain: could not create a {}x{} map texture", width, height);
        }
    }

    template<typename T>
    void UploadRect(ID3D11DeviceContext* context, ID3D11Texture2D* texture, const std::vector<T>& data, int width, TerrainRect& rect)
    {
        if (rect.IsEmpty() || !texture)
        {
            rect = TerrainRect();
            return;
        }
        D3D11_BOX box{};
        box.left = rect.X0;
        box.right = rect.X1;
        box.top = rect.Z0;
        box.bottom = rect.Z1;
        box.front = 0;
        box.back = 1;
        context->UpdateSubresource(texture, 0, &box, &data[static_cast<size_t>(rect.Z0) * width + rect.X0], width * sizeof(T), 0);
        rect = TerrainRect();
    }
}

void TerrainData::Upload(ID3D11Device* device, ID3D11DeviceContext* context)
{
    if (!IsValid())
    {
        return;
    }
    const int vertices = VertexCount();
    if (!m_gpuCreated)
    {
        CreateMap(device, vertices, vertices, DXGI_FORMAT_R32_FLOAT, Heights.data(), sizeof(float), m_heightTexture, HeightSRV);
        CreateMap(device, vertices, vertices, DXGI_FORMAT_R16G16_SNORM, m_normals.data(), sizeof(uint32_t), m_normalTexture, NormalSRV);
        CreateMap(device, Resolution, Resolution, DXGI_FORMAT_R8G8B8A8_UNORM, Splat[0].data(), sizeof(uint32_t), m_splatTexture[0], SplatSRV[0]);
        CreateMap(device, Resolution, Resolution, DXGI_FORMAT_R8G8B8A8_UNORM, Splat[1].data(), sizeof(uint32_t), m_splatTexture[1], SplatSRV[1]);
        CreateMap(device, Resolution, Resolution, DXGI_FORMAT_R8_UNORM, Holes.data(), sizeof(uint8_t), m_holeTexture, HoleSRV);
        CreateMap(device, Resolution, Resolution, DXGI_FORMAT_R8G8B8A8_UNORM, Grass.data(), sizeof(uint32_t), m_grassTexture, GrassSRV);
        m_gpuCreated = true;
        m_dirtyHeights = m_dirtySplat = m_dirtyHoles = m_dirtyGrass = TerrainRect();
        return;
    }
    if (!m_dirtyHeights.IsEmpty())
    {
        TerrainRect normals = m_dirtyHeights;
        UploadRect(context, m_heightTexture.Get(), Heights, vertices, m_dirtyHeights);
        UploadRect(context, m_normalTexture.Get(), m_normals, vertices, normals);
    }
    if (!m_dirtySplat.IsEmpty())
    {
        TerrainRect second = m_dirtySplat;
        UploadRect(context, m_splatTexture[0].Get(), Splat[0], Resolution, m_dirtySplat);
        UploadRect(context, m_splatTexture[1].Get(), Splat[1], Resolution, second);
    }
    UploadRect(context, m_holeTexture.Get(), Holes, Resolution, m_dirtyHoles);
    UploadRect(context, m_grassTexture.Get(), Grass, Resolution, m_dirtyGrass);
}

// ======================================================================================================================
// TerrainData: files. Per cell maps are run length encoded, they are mostly one value

namespace
{
    constexpr uint32_t TerrainFileMagic = 0x4E525453; // "STRN"
    constexpr uint32_t TerrainFileVersion = 4;

    template<typename T>
    void WritePod(std::ofstream& out, const T& value)
    {
        out.write(reinterpret_cast<const char*>(&value), sizeof(T));
    }

    template<typename T>
    bool ReadPod(std::ifstream& in, T& value)
    {
        in.read(reinterpret_cast<char*>(&value), sizeof(T));
        return static_cast<bool>(in);
    }

    template<typename T>
    void WriteRle(std::ofstream& out, const std::vector<T>& values)
    {
        std::vector<std::pair<T, uint32_t>> runs;
        for (const T& value : values)
        {
            if (!runs.empty() && runs.back().first == value && runs.back().second < 0xFFFFFFFFu)
            {
                runs.back().second++;
            }
            else
            {
                runs.emplace_back(value, 1u);
            }
        }
        WritePod(out, static_cast<uint64_t>(runs.size()));
        for (const auto& [value, count] : runs)
        {
            WritePod(out, value);
            WritePod(out, count);
        }
    }

    template<typename T>
    bool ReadRle(std::ifstream& in, std::vector<T>& values, size_t expected)
    {
        uint64_t runCount = 0;
        if (!ReadPod(in, runCount))
        {
            return false;
        }
        values.clear();
        values.reserve(expected);
        for (uint64_t i = 0; i < runCount; i++)
        {
            T value{};
            uint32_t count = 0;
            if (!ReadPod(in, value) || !ReadPod(in, count) || values.size() + count > expected)
            {
                return false;
            }
            values.insert(values.end(), count, value);
        }
        return values.size() == expected;
    }
}

bool TerrainData::Save()
{
    if (!IsValid() || File.empty())
    {
        return false;
    }
    const fs::path path = IOManager::ProjectDirectory / File;
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    // Written next to the file first, a failed save leaves the old file alone
    const fs::path temporary = path.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            Logger::Error("Could not write terrain {}", path.string());
            return false;
        }
        WritePod(out, TerrainFileMagic);
        WritePod(out, TerrainFileVersion);
        WritePod(out, static_cast<int32_t>(Resolution));
        WritePod(out, CellSize);
        out.write(reinterpret_cast<const char*>(Heights.data()), Heights.size() * sizeof(float));
        WriteRle(out, Splat[0]);
        WriteRle(out, Splat[1]);
        WriteRle(out, Holes);
        WriteRle(out, Grass);
        WritePod(out, static_cast<uint32_t>(Details.size()));
        for (const auto& [model, poses] : Details)
        {
            WritePod(out, static_cast<uint32_t>(model.size()));
            out.write(model.data(), model.size());
            WritePod(out, static_cast<uint32_t>(poses.size()));
            out.write(reinterpret_cast<const char*>(poses.data()), poses.size() * sizeof(Math::Matrix));
        }
        if (!out)
        {
            Logger::Error("Could not write terrain {}", path.string());
            return false;
        }
    }
    fs::rename(temporary, path, error);
    if (error)
    {
        fs::remove(path, error);
        fs::rename(temporary, path, error);
        if (error)
        {
            Logger::Error("Could not replace terrain {}: {}", path.string(), error.message());
            return false;
        }
    }
    Dirty = false;
    Logger::Info("Saved terrain {}", File.generic_string());
    return true;
}

bool TerrainData::Load(const fs::path& file)
{
    const fs::path path = IOManager::ProjectDirectory / file;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
    {
        return false;
    }
    uint32_t magic = 0, version = 0;
    int32_t resolution = 0;
    float cellSize = 1.0f;
    if (!ReadPod(in, magic) || magic != TerrainFileMagic || !ReadPod(in, version) || version != TerrainFileVersion ||
        !ReadPod(in, resolution) || !ReadPod(in, cellSize) || resolution <= 0 || resolution > 16384)
    {
        Logger::Error("Terrain {} isn't a terrain file this version can read", path.string());
        return false;
    }
    Resolution = resolution;
    CellSize = cellSize;
    const size_t vertices = static_cast<size_t>(resolution + 1) * (resolution + 1);
    const size_t cells = static_cast<size_t>(resolution) * resolution;
    Heights.resize(vertices);
    in.read(reinterpret_cast<char*>(Heights.data()), vertices * sizeof(float));
    bool ok = static_cast<bool>(in) && ReadRle(in, Splat[0], cells) && ReadRle(in, Splat[1], cells) && ReadRle(in, Holes, cells) && ReadRle(in, Grass, cells);
    uint32_t modelCount = 0;
    Details.clear();
    if (ok && ReadPod(in, modelCount))
    {
        for (uint32_t i = 0; i < modelCount && ok; i++)
        {
            uint32_t nameLength = 0, poseCount = 0;
            ok = ReadPod(in, nameLength) && nameLength < 4096;
            std::string name(nameLength, '\0');
            if (ok)
            {
                in.read(name.data(), nameLength);
                ok = ReadPod(in, poseCount) && poseCount < 50000000u;
            }
            if (ok)
            {
                std::vector<Math::Matrix> poses(poseCount);
                in.read(reinterpret_cast<char*>(poses.data()), poseCount * sizeof(Math::Matrix));
                ok = static_cast<bool>(in);
                Details[name] = std::move(poses);
            }
        }
    }
    if (!ok)
    {
        Logger::Error("Terrain {} is damaged, it could not be read", path.string());
        Heights.clear();
        Resolution = 0;
        return false;
    }
    File = file;
    m_gpuCreated = false;
    BuildCaches();
    Dirty = false;
    Version++;
    DetailVersion++;
    return true;
}

void TerrainData::SaveAll()
{
    auto& registry = Registry();
    for (auto it = registry.begin(); it != registry.end();)
    {
        if (auto data = it->second.lock())
        {
            if (data->Dirty)
            {
                data->Save();
            }
            ++it;
        }
        else
        {
            it = registry.erase(it);
        }
    }
}

std::shared_ptr<TerrainData> TerrainData::Find(const fs::path& file)
{
    if (file.empty())
    {
        return nullptr;
    }
    auto it = Registry().find(RegistryKey(file));
    return it != Registry().end() ? it->second.lock() : nullptr;
}

void TerrainData::Register(const std::shared_ptr<TerrainData>& data)
{
    if (data && !data->File.empty())
    {
        Registry()[RegistryKey(data->File)] = data;
    }
}

fs::path TerrainData::MakeUniqueFile(const std::string& baseName)
{
    std::string base;
    for (char c : baseName)
    {
        base += (isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') ? c : '_';
    }
    if (base.empty())
    {
        base = "Terrain";
    }
    std::error_code error;
    for (int i = 0;; i++)
    {
        const fs::path candidate = fs::path("Terrain") / (base + (i == 0 ? std::string() : "_" + std::to_string(i)) + ".terrain");
        if (!Find(candidate) && !fs::exists(IOManager::ProjectDirectory / candidate, error))
        {
            return candidate;
        }
    }
}

std::shared_ptr<TerrainData> TerrainData::Clone() const
{
    auto copy = std::make_shared<TerrainData>();
    copy->Resolution = Resolution;
    copy->CellSize = CellSize;
    copy->Heights = Heights;
    copy->Splat = Splat;
    copy->Holes = Holes;
    copy->Grass = Grass;
    copy->Details = Details;
    copy->BuildCaches();
    copy->Dirty = true;
    return copy;
}

// ======================================================================================================================
// TerrainComponent

TerrainComponent::TerrainComponent(GameObject* owner)
    : Component(owner)
{
    m_actor = PhysXManager::GetInstance()->CreateActor(PhysXManager::PhysicsType::StaticActor, GetTerrainToWorld());
    if (m_actor)
    {
        m_actor->userData = m_owner;
    }
    m_actorPose = GetTerrainToWorld();
}

TerrainComponent::~TerrainComponent()
{
    ReleasePhysics();
    ReleaseDetailCollision();
    if (m_actor)
    {
        m_actor->release();
        m_actor = nullptr;
    }
    TerrainRenderer::Forget(this);
}

void TerrainComponent::OnActiveChanged(bool active)
{
    // Inactive terrain must not be collided with, the actor is kept so the terrain can come back
    PxScene* scene = PhysXManager::GetInstance()->GetScene();
    if (m_actor == nullptr || scene == nullptr)
    {
        return;
    }
    if (!active && m_actor->getScene())
    {
        scene->removeActor(*m_actor);
    }
    else if (active && m_actor->getScene() == nullptr)
    {
        scene->addActor(*m_actor);
    }
    if (m_detailActor)
    {
        if (!active && m_detailActor->getScene())
        {
            scene->removeActor(*m_detailActor);
        }
        else if (active && m_detailActor->getScene() == nullptr)
        {
            scene->addActor(*m_detailActor);
        }
    }
}

physx::PxRigidActor* TerrainComponent::GetActor()
{
    return m_actor;
}

Math::Matrix TerrainComponent::GetTerrainToWorld() const
{
    // Position and rotation of the object, without its scale. The rows are normalized in place (GetLeft is the negated
    // x row, SetLeft writes it as given)
    Math::Matrix matrix = m_owner->GetWorldMatrix();
    for (int row = 0; row < 3; row++)
    {
        const float length = std::sqrt(matrix.data[row][0] * matrix.data[row][0] + matrix.data[row][1] * matrix.data[row][1] + matrix.data[row][2] * matrix.data[row][2]);
        if (length < 1e-6f)
        {
            Math::Matrix translation;
            translation.SetPosition(matrix.GetPosition());
            return translation;
        }
        for (int column = 0; column < 3; column++)
        {
            matrix.data[row][column] /= length;
        }
    }
    return matrix;
}

Math::Vector3 TerrainComponent::WorldToTerrain(const Math::Vector3& world) const
{
    return world.Transform(GetTerrainToWorld().GetInverse());
}

Math::Vector3 TerrainComponent::TerrainToWorld(const Math::Vector3& local) const
{
    return local.Transform(GetTerrainToWorld());
}

void TerrainComponent::CreateFlat(int resolution, float cellSize, float height)
{
    auto data = std::make_shared<TerrainData>();
    data->Create(resolution, cellSize, height);
    data->File = m_data && !m_data->File.empty() ? m_data->File : TerrainData::MakeUniqueFile(m_owner->GetName());
    SetData(data);
    if (m_layers.empty())
    {
        m_layers.emplace_back();
    }
}

void TerrainComponent::SetData(std::shared_ptr<TerrainData> data)
{
    m_data = std::move(data);
    if (m_data)
    {
        m_data->Dirty = true;
        TerrainData::Register(m_data);
    }
    // Everything derived from the old data goes
    ReleasePhysics();
    m_detailBatchVersion = ~0u;
}

bool TerrainComponent::IsDataShared() const
{
    if (!m_data || m_data.use_count() < 2)
    {
        return false;
    }
    // Copies held by undo actions or the renderer don't count, other terrains in the scene do
    for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
    {
        auto terrain = object->GetComponentOfType<TerrainComponent>();
        if (terrain && terrain.get() != this && terrain->m_data == m_data)
        {
            return true;
        }
    }
    return false;
}

void TerrainComponent::MakeDataUnique()
{
    if (!m_data)
    {
        return;
    }
    auto copy = m_data->Clone();
    copy->File = TerrainData::MakeUniqueFile(m_owner->GetName());
    SetData(copy);
}

// ---- Physics: one static actor, a PhysX height field per chunk of PhysicsChunkCells cells

void TerrainComponent::ReleasePhysics()
{
    for (PxShape* shape : m_chunkShapes)
    {
        if (shape && m_actor)
        {
            m_actor->detachShape(*shape);
        }
    }
    m_chunkShapes.clear();
    m_chunkPhysicsVersion.clear();
    m_collisionBuilt = false;
}

// ---- Painted detail collision: shapes on their own static actor while the game plays

namespace
{
    // A generated tree's trunk as an upright capsule in model space
    struct TrunkFit
    {
        std::weak_ptr<Model> Source;
        bool Valid = false;
        float CenterX = 0.0f;
        float CenterZ = 0.0f;
        float Radius = 0.0f;
        float Bottom = 0.0f;
        float Top = 0.0f;
        float ModelHeight = 0.0f; // Every vertex, leaves too
    };

    void GatherModelVertices(const SubMesh& subMesh, const Math::Matrix& parent, std::vector<std::pair<Math::Vector3, uint32_t>>& out)
    {
        const Math::Matrix matrix = subMesh.m_localMatrix * parent;
        if (subMesh.m_mesh)
        {
            for (const Mesh::Vertex& vertex : subMesh.m_mesh->vertexes)
            {
                out.emplace_back(vertex.position.Transform(matrix), vertex.color);
            }
        }
        for (const SubMesh& child : subMesh.m_submeshes)
        {
            GatherModelVertices(child, matrix, out);
        }
    }

    const TrunkFit& FitTrunk(const std::shared_ptr<Model>& model)
    {
        static std::unordered_map<const Model*, TrunkFit> cache;
        TrunkFit& fit = cache[model.get()];
        if (fit.Source.lock() == model)
        {
            return fit;
        }
        fit = TrunkFit{};
        fit.Source = model;

        std::vector<std::pair<Math::Vector3, uint32_t>> vertices;
        GatherModelVertices(model->m_root, Math::Matrix(), vertices);
        if (!vertices.empty())
        {
            const auto [low, high] = std::minmax_element(vertices.begin(), vertices.end(), [](const auto& a, const auto& b) { return a.first.y < b.first.y; });
            fit.ModelHeight = high->first.y - low->first.y;
        }
        // The tree generator's trunk has no sway (vertex color g) and no flutter (b); branches start swaying where they
        // leave it, leaf cards always sway. Other models: every vertex
        const bool generated = model->HasLods();
        std::vector<Math::Vector3> trunk;
        for (const auto& [position, color] : vertices)
        {
            if (!generated || (color & 0x00FFFF00u) == 0)
            {
                trunk.push_back(position);
            }
        }
        if (trunk.size() < 8)
        {
            return fit;
        }
        float bottom = FLT_MAX;
        float top = -FLT_MAX;
        for (const Math::Vector3& p : trunk)
        {
            bottom = std::min(bottom, p.y);
            top = std::max(top, p.y);
        }
        // The radius from a band above the root flare
        const float height = top - bottom;
        const float bandLow = bottom + std::min(0.3f, height * 0.1f);
        const float bandHigh = bottom + std::clamp(height * 0.2f, 0.5f, 1.8f);
        double sumX = 0.0, sumZ = 0.0;
        int count = 0;
        for (const Math::Vector3& p : trunk)
        {
            if (p.y >= bandLow && p.y <= bandHigh)
            {
                sumX += p.x;
                sumZ += p.z;
                count++;
            }
        }
        if (count < 4)
        {
            return fit;
        }
        fit.CenterX = static_cast<float>(sumX / count);
        fit.CenterZ = static_cast<float>(sumZ / count);
        std::vector<float> distances;
        distances.reserve(count);
        for (const Math::Vector3& p : trunk)
        {
            if (p.y >= bandLow && p.y <= bandHigh)
            {
                distances.push_back(std::sqrt((p.x - fit.CenterX) * (p.x - fit.CenterX) + (p.z - fit.CenterZ) * (p.z - fit.CenterZ)));
            }
        }
        // Most of the ring (a few branch roots in the band don't widen it)
        const size_t index = distances.size() * 8 / 10;
        std::nth_element(distances.begin(), distances.begin() + index, distances.end());
        fit.Radius = distances[index];
        fit.Bottom = bottom;
        fit.Top = top;
        fit.Valid = fit.Radius > 0.0f && height > 0.0f;
        return fit;
    }
}

void TerrainComponent::Start()
{
    m_detailCollisionWanted = true;
    BuildDetailCollision();
}

void TerrainComponent::Reset()
{
    m_detailCollisionWanted = false;
    ReleaseDetailCollision();
    if (!m_removedDetails.empty() && m_data)
    {
        for (auto& [modelName, pose] : m_removedDetails)
        {
            m_data->Details[modelName].push_back(pose);
        }
        m_data->DetailsChanged();
        m_data->Dirty = m_dirtyBeforeRemovals;
    }
    m_removedDetails.clear();
}

bool TerrainComponent::RemovePaintedDetail(const std::string& modelName, size_t index)
{
    if (!HasData())
    {
        return false;
    }
    auto it = m_data->Details.find(modelName);
    if (it == m_data->Details.end() || index >= it->second.size())
    {
        return false;
    }
    if (m_removedDetails.empty())
    {
        m_dirtyBeforeRemovals = m_data->Dirty;
    }
    m_removedDetails.emplace_back(modelName, it->second[index]);
    it->second.erase(it->second.begin() + index);
    m_data->DetailsChanged();
    if (m_detailCollisionWanted)
    {
        BuildDetailCollision();
    }
    return true;
}

void TerrainComponent::ReleaseDetailCollision()
{
    if (m_detailActor)
    {
        if (m_detailActor->getScene())
        {
            m_detailActor->getScene()->removeActor(*m_detailActor);
        }
        m_detailActor->release();
        m_detailActor = nullptr;
    }
}

void TerrainComponent::BuildDetailCollision()
{
    ReleaseDetailCollision();
    if (!HasData())
    {
        return;
    }
    m_detailCollisionVersion = m_data->DetailVersion;
    PhysXManager* physics = PhysXManager::GetInstance();
    PxMaterial* material = physics->GetDefaultMaterial();
    size_t shapes = 0;
    for (const auto& [modelName, poses] : m_data->Details)
    {
        if (poses.empty())
        {
            continue;
        }
        auto model = ResourceManager::GetInstance()->GetResource<Model>(modelName, true);
        if (!model)
        {
            continue;
        }
        using Shape = TerrainDetailType::CollisionShape;
        Shape collision = Shape::Auto;
        for (const TerrainDetailType& type : m_detailTypes)
        {
            if (type.Model == model)
            {
                collision = type.Collision;
            }
        }
        const TrunkFit* trunk = nullptr;
        if (collision == Shape::Auto)
        {
            // Trees: the trunk. Bushes (short, often several thin stems that would fit as one fat trunk) are walked
            // through. Rocks and the rest: their hull
            if (model->HasLods())
            {
                constexpr float SmallestTree = 3.0f;
                constexpr float SmallestTrunk = 0.06f;
                trunk = &FitTrunk(model);
                if (!trunk->Valid || trunk->ModelHeight < SmallestTree || trunk->Radius < SmallestTrunk)
                {
                    continue;
                }
                collision = Shape::Trunk;
            }
            else
            {
                collision = Shape::ConvexHull;
            }
        }
        if (collision == Shape::None)
        {
            continue;
        }
        if (collision == Shape::Trunk && !trunk)
        {
            trunk = &FitTrunk(model);
            if (!trunk->Valid)
            {
                Logger::Warning("Terrain {}: no trunk found in {}, its painted copies use the convex hull", m_owner->GetName(), modelName);
                collision = Shape::ConvexHull;
            }
        }
        PxConvexMesh* convex = collision == Shape::ConvexHull ? physics->GetModelConvexMesh(model.get()) : nullptr;
        PxTriangleMesh* triangles = collision == Shape::TriangleMesh ? physics->GetModelTriangleMesh(model.get()) : nullptr;
        if ((collision == Shape::ConvexHull && !convex) || (collision == Shape::TriangleMesh && !triangles))
        {
            Logger::Warning("Terrain {}: PhysX could not cook the collision of {}, its painted copies have none", m_owner->GetName(), modelName);
            continue;
        }

        if (!m_detailActor)
        {
            m_detailActor = physics->CreateActor(PhysXManager::PhysicsType::StaticActor, GetTerrainToWorld());
            if (!m_detailActor)
            {
                return;
            }
            m_detailActor->userData = m_owner;
        }
        for (const Math::Matrix& pose : poses)
        {
            // The pose is in terrain space, the actor sits where the terrain does
            PxTransform localPose;
            Math::Vector3 scale;
            PhysXManager::DecomposeForShape(pose, localPose, scale);
            PxShape* shape = nullptr;
            if (collision == Shape::Trunk)
            {
                const float s = (std::fabs(scale.x) + std::fabs(scale.y) + std::fabs(scale.z)) / 3.0f;
                const float radius = trunk->Radius * s;
                const float halfHeight = std::max((trunk->Top - trunk->Bottom) * 0.5f * s - radius, 0.01f);
                // PhysX capsules lie along x, turned upright
                const PxTransform capsule(PxVec3(trunk->CenterX * s, (trunk->Bottom + trunk->Top) * 0.5f * s, trunk->CenterZ * s), PxQuat(PxHalfPi, PxVec3(0.0f, 0.0f, 1.0f)));
                shape = PxRigidActorExt::createExclusiveShape(*m_detailActor, PxCapsuleGeometry(radius, halfHeight), *material);
                if (shape)
                {
                    shape->setLocalPose(localPose.transform(capsule));
                }
            }
            else
            {
                const PxMeshScale meshScale(PxVec3(scale.x, scale.y, scale.z));
                shape = convex ? PxRigidActorExt::createExclusiveShape(*m_detailActor, PxConvexMeshGeometry(convex, meshScale), *material)
                    : PxRigidActorExt::createExclusiveShape(*m_detailActor, PxTriangleMeshGeometry(triangles, meshScale), *material);
                if (shape)
                {
                    shape->setLocalPose(localPose);
                }
            }
            if (shape)
            {
                // Game ray casts (Physics::Raycast) only see shapes in query group 1
                PxFilterData filter;
                filter.word0 = 1;
                shape->setQueryFilterData(filter);
                shapes++;
            }
        }
    }
    if (m_detailActor && !m_owner->IsActive() && m_detailActor->getScene())
    {
        m_detailActor->getScene()->removeActor(*m_detailActor);
    }
    if (shapes > 0)
    {
        Logger::Info("Terrain {}: {} painted details collide", m_owner->GetName(), shapes);
    }
}

void TerrainComponent::RebuildPhysicsChunk(int chunkX, int chunkZ)
{
    const int chunks = m_data->GetPhysicsChunksPerSide();
    const size_t index = static_cast<size_t>(chunkZ) * chunks + chunkX;
    if (m_chunkShapes[index])
    {
        m_actor->detachShape(*m_chunkShapes[index]);
        m_chunkShapes[index] = nullptr;
    }

    const int x0 = chunkX * TerrainData::PhysicsChunkCells;
    const int z0 = chunkZ * TerrainData::PhysicsChunkCells;
    const int cellsX = std::min(TerrainData::PhysicsChunkCells, m_data->Resolution - x0);
    const int cellsZ = std::min(TerrainData::PhysicsChunkCells, m_data->Resolution - z0);
    if (cellsX <= 0 || cellsZ <= 0)
    {
        return;
    }
    float low = FLT_MAX;
    float high = -FLT_MAX;
    for (int z = 0; z <= cellsZ; z++)
    {
        for (int x = 0; x <= cellsX; x++)
        {
            const float h = m_data->GetHeight(x0 + x, z0 + z);
            low = std::min(low, h);
            high = std::max(high, h);
        }
    }
    const float range = std::max(high - low, 0.001f);
    const float heightScale = range / 32767.0f;

    // Rows go along x, columns along z. A sample's materials are those of the cell it is the first corner of
    std::vector<PxHeightFieldSample> samples(static_cast<size_t>(cellsX + 1) * (cellsZ + 1));
    bool anyHole = false;
    bool allHoles = true;
    for (int x = 0; x <= cellsX; x++)
    {
        for (int z = 0; z <= cellsZ; z++)
        {
            PxHeightFieldSample& sample = samples[static_cast<size_t>(x) * (cellsZ + 1) + z];
            sample.height = static_cast<PxI16>(std::lround((m_data->GetHeight(x0 + x, z0 + z) - low) / heightScale));
            bool hole = false;
            if (x < cellsX && z < cellsZ)
            {
                hole = m_data->Holes[static_cast<size_t>(z0 + z) * m_data->Resolution + (x0 + x)] != 0;
                anyHole |= hole;
                allHoles &= hole;
            }
            sample.materialIndex0 = hole ? PxHeightFieldMaterial::eHOLE : 0;
            sample.materialIndex1 = hole ? PxHeightFieldMaterial::eHOLE : 0;
            sample.clearTessFlag();
        }
    }
    if (allHoles)
    {
        return;
    }

    PxHeightFieldDesc desc;
    desc.format = PxHeightFieldFormat::eS16_TM;
    desc.nbRows = cellsX + 1;
    desc.nbColumns = cellsZ + 1;
    desc.samples.data = samples.data();
    desc.samples.stride = sizeof(PxHeightFieldSample);
    PxHeightField* heightField = PxCreateHeightField(desc, PhysXManager::GetInstance()->GetPhysics()->getPhysicsInsertionCallback());
    if (!heightField)
    {
        Logger::Error("Terrain {}: PhysX could not create the height field of chunk {}, {}", m_owner->GetName(), chunkX, chunkZ);
        return;
    }
    PxHeightFieldGeometry geometry(heightField, PxMeshGeometryFlags(), heightScale, m_data->CellSize, m_data->CellSize);
    PxShape* shape = PxRigidActorExt::createExclusiveShape(*m_actor, geometry, *PhysXManager::GetInstance()->GetDefaultMaterial());
    heightField->release(); // The shape keeps it
    if (shape)
    {
        shape->setLocalPose(PxTransform(PxVec3(x0 * m_data->CellSize, low, z0 * m_data->CellSize)));
        // Game ray casts (Physics::Raycast) only see shapes in query group 1, like meshes and brushes
        PxFilterData filter;
        filter.word0 = 1;
        shape->setQueryFilterData(filter);
    }
    m_chunkShapes[index] = shape;
    (void)anyHole;
}

void TerrainComponent::SyncPhysics()
{
    if (!m_actor)
    {
        return;
    }
    const Math::Matrix pose = GetTerrainToWorld();
    if (memcmp(&pose, &m_actorPose, sizeof(Math::Matrix)) != 0)
    {
        m_actor->setGlobalPose(PhysXManager::MatrixToPxTransform(pose));
        if (m_detailActor)
        {
            m_detailActor->setGlobalPose(PhysXManager::MatrixToPxTransform(pose));
        }
        m_actorPose = pose;
    }
    // Details painted while playing (or new terrain data) get their collision too
    if (m_detailCollisionWanted && HasData() && m_detailCollisionVersion != m_data->DetailVersion)
    {
        BuildDetailCollision();
    }
    if (!HasData() || !m_settings.Collision)
    {
        if (m_collisionBuilt)
        {
            ReleasePhysics();
        }
        return;
    }
    const int chunks = m_data->GetPhysicsChunksPerSide();
    const size_t count = static_cast<size_t>(chunks) * chunks;
    if (m_chunkShapes.size() != count || m_data->ChunkPhysicsVersion.size() != count)
    {
        ReleasePhysics();
        m_chunkShapes.assign(count, nullptr);
        m_chunkPhysicsVersion.assign(count, 0u);
    }
    m_collisionBuilt = true;
    for (int z = 0; z < chunks; z++)
    {
        for (int x = 0; x < chunks; x++)
        {
            const size_t i = static_cast<size_t>(z) * chunks + x;
            if (m_chunkPhysicsVersion[i] != m_data->ChunkPhysicsVersion[i])
            {
                RebuildPhysicsChunk(x, z);
                m_chunkPhysicsVersion[i] = m_data->ChunkPhysicsVersion[i];
            }
        }
    }
}

// ---- Painted details: batches per physics chunk and sub mesh, so far chunks are skipped

namespace
{
    struct FlatSubMesh
    {
        std::shared_ptr<Mesh> Mesh;
        uint8_t MaterialIndex;
        Math::Matrix Local;
    };

    void FlattenSubMeshes(const SubMesh& subMesh, const Math::Matrix& parent, std::vector<FlatSubMesh>& out)
    {
        const Math::Matrix local = subMesh.m_localMatrix * parent;
        if (subMesh.m_mesh)
        {
            out.push_back({ subMesh.m_mesh, subMesh.m_materialIndex, local });
        }
        for (const SubMesh& child : subMesh.m_submeshes)
        {
            FlattenSubMeshes(child, local, out);
        }
    }
}

namespace
{
    // Closest distance from a point to a box (0 inside)
    float DistanceToBox(const Math::Vector3& p, const Math::Vector3& low, const Math::Vector3& high)
    {
        const float dx = std::max({ low.x - p.x, 0.0f, p.x - high.x });
        const float dy = std::max({ low.y - p.y, 0.0f, p.y - high.y });
        const float dz = std::max({ low.z - p.z, 0.0f, p.z - high.z });
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    void MixHash(size_t& hash, size_t value)
    {
        hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
    }

    void HashSubMesh(const SubMesh& subMesh, size_t& hash)
    {
        MixHash(hash, std::hash<const void*>{}(subMesh.m_mesh.get()));
        MixHash(hash, subMesh.m_materialIndex);
        for (const SubMesh& child : subMesh.m_submeshes)
        {
            HashSubMesh(child, hash);
        }
    }

    // What a model draws with: its meshes, their material slots and the materials in them, every LOD. Batches made from
    // a model keep its meshes and materials, they compare this every frame: a material assigned to the model (or a
    // reimport) showed only after the scene was loaded again
    size_t ModelDrawHash(Model& model)
    {
        size_t hash = 0;
        HashSubMesh(model.m_root, hash);
        for (const SubMesh& lod : model.m_lods)
        {
            HashSubMesh(lod, hash);
        }
        for (const auto& material : model.GetMaterials())
        {
            MixHash(hash, std::hash<const void*>{}(material.get()));
        }
        return hash;
    }
}

void TerrainComponent::RebuildDetailBatches()
{
    m_detailBatches.clear();
    m_detailGroups.clear();
    m_detailModels.clear();
    m_lodModels.clear();
    m_lodBuckets.clear();
    if (!HasData())
    {
        return;
    }
    const Math::Matrix toWorld = GetTerrainToWorld();
    const int chunks = m_data->GetPhysicsChunksPerSide();
    const float chunkSize = TerrainData::PhysicsChunkCells * m_data->CellSize;
    auto* instanceManager = RenderManager::GetInstance()->GetInstanceManager();

    // Models with LODs (the tree generator's): small buckets that each pick one LOD by their distance to the
    // camera, so a bucket never gets less detail than its closest instance needs. Far chunks draw every instance's
    // last LOD (the impostor) in one batch
    const auto buildLodBatches = [&](const std::shared_ptr<Model>& model, const std::vector<Math::Matrix>& poses, float cullDistance)
    {
        const float bucketSize = 32.0f;
        const int buckets = std::max(static_cast<int>(std::ceil(m_data->GetSize() / bucketSize)), 1);
        const int lodCount = model->GetLodCount();
        const auto& materials = model->GetMaterials();
        const Math::Vector3 modelMin = model->GetBoundingBoxMin();
        const Math::Vector3 modelMax = model->GetBoundingBoxMax();
        const float radius = std::max((modelMax - modelMin).Length() * 0.5f, 0.5f) + (modelMax + modelMin).Length() * 0.5f;
        std::vector<std::vector<FlatSubMesh>> lodMeshes(lodCount);
        for (int lod = 0; lod < lodCount; lod++)
        {
            FlattenSubMeshes(model->GetLodRoot(lod), Math::Matrix(), lodMeshes[lod]);
        }
        auto materialOf = [&materials](uint8_t index) { return index < materials.size() ? materials[index] : (materials.empty() ? nullptr : materials[0]); };

        struct Bucket
        {
            std::vector<Math::Matrix> Poses;
            Math::Vector3 Low = Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX);
            Math::Vector3 High = Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
            float Scale = 0.01f;
            float MinScale = FLT_MAX;
            void Add(const Math::Matrix& pose)
            {
                Poses.push_back(pose);
                const Math::Vector3 p = pose.GetPosition();
                Low = Math::Vector3(std::min(Low.x, p.x), std::min(Low.y, p.y), std::min(Low.z, p.z));
                High = Math::Vector3(std::max(High.x, p.x), std::max(High.y, p.y), std::max(High.z, p.z));
                const Math::Vector3 s = pose.GetScale();
                Scale = std::max(Scale, std::max(s.x, std::max(s.y, s.z)));
                MinScale = std::min(MinScale, std::max(s.x, std::max(s.y, s.z)));
            }
        };
        std::map<int, Bucket> fine;
        std::map<int, Bucket> coarse;
        std::map<int, int> fineToChunk;
        for (const Math::Matrix& pose : poses)
        {
            const Math::Vector3 p = pose.GetPosition();
            const int bx = std::clamp(static_cast<int>(p.x / bucketSize), 0, buckets - 1);
            const int bz = std::clamp(static_cast<int>(p.z / bucketSize), 0, buckets - 1);
            const int cx = std::clamp(static_cast<int>(p.x / chunkSize), 0, std::max(chunks - 1, 0));
            const int cz = std::clamp(static_cast<int>(p.z / chunkSize), 0, std::max(chunks - 1, 0));
            const Math::Matrix world = pose * toWorld;
            fine[bz * buckets + bx].Add(world);
            coarse[cz * chunks + cx].Add(world);
            fineToChunk[bz * buckets + bx] = cz * chunks + cx;
        }
        const auto addBatches = [&](const Bucket& bucket, int lod, float minDistance, float maxDistance, int group, bool isCoarse)
        {
            const float reach = radius * bucket.Scale;
            const Math::Vector3 pad(reach, reach, reach);
            for (const FlatSubMesh& subMesh : lodMeshes[lod])
            {
                std::vector<Math::Matrix> matrices;
                matrices.reserve(bucket.Poses.size());
                for (const Math::Matrix& pose : bucket.Poses)
                {
                    matrices.push_back(subMesh.Local * pose);
                }
                DetailBatch batch;
                batch.Mesh = subMesh.Mesh;
                batch.Material = materialOf(subMesh.MaterialIndex);
                batch.Instances = instanceManager->CreateStaticInstanceBuffer(matrices);
                batch.Instances.BoundsMin = bucket.Low - pad;
                batch.Instances.BoundsMax = bucket.High + pad;
                batch.Center = (bucket.Low + bucket.High) * 0.5f;
                batch.MinDistance = minDistance;
                batch.CullDistance = maxDistance;
                batch.UseBox = true;
                batch.BoxMin = bucket.Low;
                batch.BoxMax = bucket.High;
                batch.Group = group;
                batch.Coarse = isCoarse;
                m_detailBatches.push_back(std::move(batch));
            }
        };
        // The model's LOD meshes for the per tree path
        LodModelBatches modelBatches;
        modelBatches.Model = model;
        modelBatches.Radius = radius;
        modelBatches.CullDistance = cullDistance;
        modelBatches.Lods.resize(lodCount);
        for (int lod = 0; lod < lodCount; lod++)
        {
            for (const FlatSubMesh& subMesh : lodMeshes[lod])
            {
                LodModelBatches::Part part;
                part.Mesh = subMesh.Mesh;
                part.Material = materialOf(subMesh.MaterialIndex);
                part.Local = subMesh.Local;
                part.Identity = true;
                for (int r = 0; r < 4; r++)
                {
                    for (int c = 0; c < 4; c++)
                    {
                        part.Identity = part.Identity && std::fabs(subMesh.Local.data[r][c] - (r == c ? 1.0f : 0.0f)) < 1e-6f;
                    }
                }
                if (part.Mesh && part.Material)
                {
                    modelBatches.Lods[lod].push_back(part);
                }
            }
        }
        const int modelIndex = static_cast<int>(m_lodModels.size());
        m_lodModels.push_back(modelBatches);

        std::map<int, int> chunkGroups;
        for (const auto& [chunk, bucket] : coarse)
        {
            DetailGroup group;
            group.BoxMin = bucket.Low;
            group.BoxMax = bucket.High;
            // The biggest tree switches to its last LOD last
            group.CoarseStart = lodCount > 1 ? model->GetLodStart(lodCount - 1, bucket.Scale) * (1.0f + Model::LodFade) : FLT_MAX;
            chunkGroups[chunk] = static_cast<int>(m_detailGroups.size());
            m_detailGroups.push_back(group);
            if (lodCount > 1)
            {
                addBatches(bucket, lodCount - 1, 0.0f, cullDistance, chunkGroups[chunk], true);
            }
        }
        for (const auto& [index, bucket] : fine)
        {
            LodBucket nearBucket;
            nearBucket.ModelIndex = modelIndex;
            nearBucket.Group = chunkGroups[fineToChunk[index]];
            nearBucket.Poses = bucket.Poses;
            nearBucket.Scales.reserve(bucket.Poses.size());
            for (const Math::Matrix& pose : bucket.Poses)
            {
                const Math::Vector3 s = pose.GetScale();
                nearBucket.Scales.push_back(std::max(s.x, std::max(s.y, s.z)));
            }
            nearBucket.Low = bucket.Low;
            nearBucket.High = bucket.High;
            nearBucket.MaxScale = bucket.Scale;
            // Past the end of the biggest tree's last geometry LOD every tree draws only its impostor
            nearBucket.ImpostorOnlyFrom = lodCount > 1 ? model->GetLodDrawEnd(lodCount - 2, bucket.Scale) : FLT_MAX;
            if (lodCount > 1)
            {
                const size_t before = m_detailBatches.size();
                addBatches(bucket, lodCount - 1, 0.0f, cullDistance, nearBucket.Group, false);
                nearBucket.Impostors.assign(std::make_move_iterator(m_detailBatches.begin() + before), std::make_move_iterator(m_detailBatches.end()));
                m_detailBatches.resize(before);
            }
            m_lodBuckets.push_back(std::move(nearBucket));
        }
    };

    for (const auto& [modelName, poses] : m_data->Details)
    {
        if (poses.empty())
        {
            continue;
        }
        auto model = ResourceManager::GetInstance()->GetResource<Model>(modelName, true);
        if (!model)
        {
            continue;
        }
        m_detailModels.push_back(model);
        float cullDistance = 300.0f;
        for (const TerrainDetailType& type : m_detailTypes)
        {
            if (type.Model == model)
            {
                cullDistance = type.CullDistance;
            }
        }
        if (model->HasLods())
        {
            buildLodBatches(model, poses, cullDistance);
            continue;
        }
        std::vector<FlatSubMesh> subMeshes;
        FlattenSubMeshes(model->m_root, Math::Matrix(), subMeshes);
        auto& materials = model->GetMaterials();
        const Math::Vector3 modelMin = model->GetBoundingBoxMin();
        const Math::Vector3 modelMax = model->GetBoundingBoxMax();
        const float radius = std::max((modelMax - modelMin).Length() * 0.5f, 0.5f) + (modelMax + modelMin).Length() * 0.5f;

        std::map<int, std::vector<Math::Matrix>> buckets;
        for (const Math::Matrix& pose : poses)
        {
            const Math::Vector3 p = pose.GetPosition();
            const int cx = std::clamp(static_cast<int>(p.x / chunkSize), 0, std::max(chunks - 1, 0));
            const int cz = std::clamp(static_cast<int>(p.z / chunkSize), 0, std::max(chunks - 1, 0));
            buckets[cz * chunks + cx].push_back(pose * toWorld);
        }
        for (const auto& [bucket, worldPoses] : buckets)
        {
            Math::Vector3 low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
            float largestScale = 1.0f;
            for (const Math::Matrix& pose : worldPoses)
            {
                const Math::Vector3 p = pose.GetPosition();
                low = Math::Vector3(std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z));
                high = Math::Vector3(std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z));
                const Math::Vector3 scale = pose.GetScale();
                largestScale = std::max(largestScale, std::max(scale.x, std::max(scale.y, scale.z)));
            }
            const float reach = radius * largestScale;
            const Math::Vector3 boundsMin = low - Math::Vector3(reach, reach, reach);
            const Math::Vector3 boundsMax = high + Math::Vector3(reach, reach, reach);
            for (const FlatSubMesh& subMesh : subMeshes)
            {
                std::vector<Math::Matrix> matrices;
                matrices.reserve(worldPoses.size());
                for (const Math::Matrix& pose : worldPoses)
                {
                    matrices.push_back(subMesh.Local * pose);
                }
                DetailBatch batch;
                batch.Mesh = subMesh.Mesh;
                batch.Material = subMesh.MaterialIndex < materials.size() ? materials[subMesh.MaterialIndex] : (materials.empty() ? nullptr : materials[0]);
                batch.Instances = instanceManager->CreateStaticInstanceBuffer(matrices);
                batch.Instances.BoundsMin = boundsMin;
                batch.Instances.BoundsMax = boundsMax;
                batch.Center = (low + high) * 0.5f;
                batch.CullDistance = cullDistance + (high - low).Length() * 0.5f;
                m_detailBatches.push_back(std::move(batch));
            }
            if (model->m_billboardBuffer && !materials.empty())
            {
                DetailBatch batch;
                batch.Billboard = true;
                batch.BillboardData = model->m_billboardBuffer;
                batch.Material = materials.back();
                batch.Instances = instanceManager->CreateStaticInstanceBuffer(worldPoses);
                batch.Center = (low + high) * 0.5f;
                batch.CullDistance = cullDistance + (high - low).Length() * 0.5f;
                m_detailBatches.push_back(std::move(batch));
            }
        }
    }
}

void TerrainComponent::Render()
{
    if (!HasData())
    {
        return;
    }
    SyncPhysics();
    RenderManager::GetInstance()->GetInstanceManager()->AddInstance(this);

    const Math::Matrix toWorld = GetTerrainToWorld();
    const auto detailModelHash = [this]()
    {
        size_t hash = 0;
        for (const auto& model : m_detailModels)
        {
            MixHash(hash, ModelDrawHash(*model));
        }
        return hash;
    };
    if (m_detailBatchVersion != m_data->DetailVersion || m_detailBatchData != m_data.get() || memcmp(&toWorld, &m_detailBatchMatrix, sizeof(Math::Matrix)) != 0 ||
        detailModelHash() != m_detailModelHash)
    {
        RebuildDetailBatches();
        m_detailBatchVersion = m_data->DetailVersion;
        m_detailBatchData = m_data.get();
        m_detailBatchMatrix = toWorld;
        m_detailModelHash = detailModelHash();
    }
    const Math::Vector3 camera = Render::GetCameraPosition();
    auto* instanceManager = RenderManager::GetInstance()->GetInstanceManager();
    for (DetailGroup& group : m_detailGroups)
    {
        group.DrawCoarse = DistanceToBox(camera, group.BoxMin, group.BoxMax) >= group.CoarseStart;
    }
    QueueNearTrees(camera);
    QueueGroundDetails(toWorld);
    for (const DetailBatch& batch : m_detailBatches)
    {
        if (batch.UseBox)
        {
            // LOD batches: a far chunk draws its coarse batch, otherwise each bucket the LOD for its distance
            const bool coarse = batch.Group >= 0 && batch.Group < static_cast<int>(m_detailGroups.size()) && m_detailGroups[batch.Group].DrawCoarse;
            if (batch.Coarse != coarse || !batch.Mesh || !batch.Material)
            {
                continue;
            }
            const Math::Vector3& low = batch.Coarse ? m_detailGroups[batch.Group].BoxMin : batch.BoxMin;
            const Math::Vector3& high = batch.Coarse ? m_detailGroups[batch.Group].BoxMax : batch.BoxMax;
            const float nearest = DistanceToBox(camera, low, high);
            // Farthest tree of the batch: its farthest box corner
            const float fx = std::max(std::fabs(camera.x - low.x), std::fabs(camera.x - high.x));
            const float fy = std::max(std::fabs(camera.y - low.y), std::fabs(camera.y - high.y));
            const float fz = std::max(std::fabs(camera.z - low.z), std::fabs(camera.z - high.z));
            const float farthest = std::sqrt(fx * fx + fy * fy + fz * fz);
            // Drawn while any of its trees can be in this LOD's band (the shader drops the others)
            if (farthest >= batch.MinDistance && nearest < batch.CullDistance)
            {
                instanceManager->AddInstance(DrawableInstance{ batch.Mesh, batch.Material }, batch.Instances);
            }
            continue;
        }
        const float distance = (batch.Center - camera).Length();
        if (batch.Billboard)
        {
            // Trees from the tree generator: billboards beyond the mesh range, with some overlap
            if (distance > batch.CullDistance * 0.6f)
            {
                instanceManager->AddInstance(DrawableInstance{ batch.BillboardData, batch.Material }, batch.Instances);
            }
        }
        else if (distance < batch.CullDistance && batch.Mesh && batch.Material)
        {
            instanceManager->AddInstance(DrawableInstance{ batch.Mesh, batch.Material }, batch.Instances);
        }
    }
}

void TerrainComponent::QueueNearTrees(const Math::Vector3& camera)
{
    auto* instanceManager = RenderManager::GetInstance()->GetInstanceManager();
    struct Range
    {
        int Bucket;
        int Lod;
        int Part; // -1 = every part of the LOD (identity locals share the range)
        uint32_t First;
        uint32_t Count;
    };
    std::vector<Range> ranges;
    m_frameMatrices.clear();
    std::vector<std::vector<Math::Matrix>> perLod;
    for (int b = 0; b < static_cast<int>(m_lodBuckets.size()); b++)
    {
        const LodBucket& bucket = m_lodBuckets[b];
        if (bucket.Group >= 0 && bucket.Group < static_cast<int>(m_detailGroups.size()) && m_detailGroups[bucket.Group].DrawCoarse)
        {
            continue;
        }
        const LodModelBatches& model = m_lodModels[bucket.ModelIndex];
        const float nearest = DistanceToBox(camera, bucket.Low, bucket.High);
        if (nearest >= model.CullDistance)
        {
            continue;
        }
        if (nearest >= bucket.ImpostorOnlyFrom)
        {
            for (const DetailBatch& batch : bucket.Impostors)
            {
                instanceManager->AddInstance(DrawableInstance{ batch.Mesh, batch.Material }, batch.Instances);
            }
            continue;
        }
        // Each tree into the LODs its own distance needs: one, or two inside a cross fade band
        const int lodCount = static_cast<int>(model.Lods.size());
        perLod.resize(lodCount);
        for (auto& list : perLod)
        {
            list.clear();
        }
        for (size_t i = 0; i < bucket.Poses.size(); i++)
        {
            const Math::Vector3 p = bucket.Poses[i].GetPosition();
            const float distance = (p - camera).Length();
            const float scale = bucket.Scales[i];
            for (int lod = 0; lod < lodCount; lod++)
            {
                const float end = lod == lodCount - 1 ? model.CullDistance : model.Model->GetLodDrawEnd(lod, scale);
                if (distance >= model.Model->GetLodDrawStart(lod, scale) && distance < end)
                {
                    perLod[lod].push_back(bucket.Poses[i]);
                }
            }
        }
        for (int lod = 0; lod < lodCount; lod++)
        {
            if (perLod[lod].empty())
            {
                continue;
            }
            const auto& parts = model.Lods[lod];
            const bool shared = std::all_of(parts.begin(), parts.end(), [](const LodModelBatches::Part& part) { return part.Identity; });
            if (shared)
            {
                ranges.push_back({ b, lod, -1, static_cast<uint32_t>(m_frameMatrices.size()), static_cast<uint32_t>(perLod[lod].size()) });
                m_frameMatrices.insert(m_frameMatrices.end(), perLod[lod].begin(), perLod[lod].end());
                continue;
            }
            for (int part = 0; part < static_cast<int>(parts.size()); part++)
            {
                ranges.push_back({ b, lod, part, static_cast<uint32_t>(m_frameMatrices.size()), static_cast<uint32_t>(perLod[lod].size()) });
                for (const Math::Matrix& pose : perLod[lod])
                {
                    m_frameMatrices.push_back(parts[part].Local * pose);
                }
            }
        }
    }
    if (m_frameMatrices.empty())
    {
        return;
    }

    // One upload for every near tree of the frame
    if (!m_frameInstanceBuffer || m_frameInstanceCapacity < m_frameMatrices.size())
    {
        uint32_t capacity = std::max<uint32_t>(m_frameInstanceCapacity, 1024);
        while (capacity < m_frameMatrices.size())
        {
            capacity *= 2;
        }
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = static_cast<UINT>(sizeof(Math::Matrix) * capacity);
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        m_frameInstanceBuffer.Reset();
        if (FAILED(Render::GetDevice()->CreateBuffer(&desc, nullptr, m_frameInstanceBuffer.GetAddressOf())))
        {
            m_frameInstanceCapacity = 0;
            return;
        }
        m_frameInstanceCapacity = capacity;
    }
    {
        LockedContext lockedContext = Render::GetContext();
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(lockedContext.GetContext()->Map(m_frameInstanceBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            return;
        }
        memcpy(mapped.pData, m_frameMatrices.data(), sizeof(Math::Matrix) * m_frameMatrices.size());
        lockedContext.GetContext()->Unmap(m_frameInstanceBuffer.Get(), 0);
    }
    for (const Range& range : ranges)
    {
        const LodBucket& bucket = m_lodBuckets[range.Bucket];
        const LodModelBatches& model = m_lodModels[bucket.ModelIndex];
        const float reach = model.Radius * bucket.MaxScale;
        const Math::Vector3 pad(reach, reach, reach);
        InstanceManager::InstanceData data{};
        data.Buffer = m_frameInstanceBuffer;
        data.FirstInstance = range.First;
        data.CurrentInstanceCount = range.Count;
        data.MaxInstanceCount = range.Count;
        // Passes cull single trees with these (the bucket box is 32 m)
        data.Matrices = m_frameMatrices.data() + range.First;
        data.BoundsMin = bucket.Low - pad;
        data.BoundsMax = bucket.High + pad;
        const auto& parts = model.Lods[range.Lod];
        for (int part = 0; part < static_cast<int>(parts.size()); part++)
        {
            if (range.Part < 0 || range.Part == part)
            {
                instanceManager->AddInstance(DrawableInstance{ parts[part].Mesh, parts[part].Material }, data);
            }
        }
    }
}

// ---- Ground details: tiny meshes from the layer materials, in a pool of cells around the camera

size_t TerrainComponent::GroundDetailSignature() const
{
    size_t hash = std::hash<const void*>{}(m_data.get());
    const auto mix = [&hash](size_t value) { hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2); };
    mix(m_data ? m_data->Version : 0u);
    mix(std::hash<float>{}(m_settings.GroundDetailDensity));
    for (const TerrainLayer& layer : m_layers)
    {
        mix(std::hash<const void*>{}(layer.Material.get()));
        if (!layer.Material)
        {
            continue;
        }
        for (const DefaultMaterial::GroundDetail& detail : layer.Material->GetGroundDetails())
        {
            mix(std::hash<std::string>{}(detail.Model));
            for (float value : { detail.Density, detail.ScaleMin, detail.ScaleMax, detail.AlignToGround, detail.Sink })
            {
                mix(std::hash<float>{}(value));
            }
            mix(detail.CastShadows ? 1u : 2u);
        }
    }
    return hash;
}

const TerrainComponent::GroundLods& TerrainComponent::GetGroundLods(const std::shared_ptr<Mesh>& mesh)
{
    GroundLods& lods = m_groundLodCache[mesh.get()];
    if (lods.Source.lock() == mesh && lods.Version == mesh->GetVersion())
    {
        return lods;
    }
    lods = GroundLods();
    lods.Source = mesh;
    lods.Version = mesh->GetVersion();
    // Each from the full mesh. Scanned rocks and debris have thousands of triangles for a few pixels on screen, the
    // GPU shaded them in tiny triangles (a third of the G-buffer pass in a forest)
    size_t previous = mesh->indices32.size();
    for (const float ratio : { 0.35f, 0.12f, 0.04f })
    {
        float error = 0.0f;
        std::shared_ptr<Mesh> simplified = MeshSimplifier::Simplify(*mesh, ratio, error);
        if (!simplified || simplified->indices32.size() * 4 > previous * 3)
        {
            break;
        }
        previous = simplified->indices32.size();
        lods.Meshes.push_back(simplified);
        lods.Errors.push_back(error);
    }
    return lods;
}

void TerrainComponent::RebuildGroundKinds()
{
    m_groundKinds.clear();
    const Math::Matrix identity;
    for (int layerIndex = 0; layerIndex < static_cast<int>(m_layers.size()) && layerIndex < TerrainData::MaxLayers; layerIndex++)
    {
        const auto& material = m_layers[layerIndex].Material;
        if (!material)
        {
            continue;
        }
        for (const DefaultMaterial::GroundDetail& detail : material->GetGroundDetails())
        {
            if (detail.Model.empty() || detail.Density <= 0.0f)
            {
                continue;
            }
            auto model = ResourceManager::GetInstance()->GetResource<Model>(detail.Model, true);
            if (!model)
            {
                continue;
            }
            GroundKind kind;
            kind.Model = model;
            kind.ModelHash = ModelDrawHash(*model);
            kind.Layer = layerIndex;
            kind.Density = detail.Density;
            kind.ScaleMin = std::min(detail.ScaleMin, detail.ScaleMax);
            kind.ScaleMax = std::max(detail.ScaleMin, detail.ScaleMax);
            kind.AlignToGround = std::clamp(detail.AlignToGround, 0.0f, 1.0f);
            kind.Sink = detail.Sink;
            kind.CastShadows = detail.CastShadows;
            std::vector<FlatSubMesh> parts;
            FlattenSubMeshes(model->m_root, Math::Matrix(), parts);
            auto& materials = model->GetMaterials();
            for (const FlatSubMesh& part : parts)
            {
                if (!part.Mesh || part.MaterialIndex >= materials.size() || !materials[part.MaterialIndex])
                {
                    continue;
                }
                GroundKind::Part drawn;
                drawn.Mesh = part.Mesh;
                drawn.Material = materials[part.MaterialIndex];
                drawn.Local = part.Local;
                drawn.Identity = memcmp(&part.Local, &identity, sizeof(Math::Matrix)) == 0;
                drawn.LocalScale = Math::Vector3(part.Local.data[0][0], part.Local.data[0][1], part.Local.data[0][2]).Length();
                const GroundLods& lods = GetGroundLods(part.Mesh);
                drawn.Lods = lods.Meshes;
                drawn.LodErrors = lods.Errors;
                kind.Parts.push_back(drawn);
                const Math::Vector3 low = part.Mesh->GetBoundingBoxMin();
                const Math::Vector3 high = part.Mesh->GetBoundingBoxMax();
                const float halfDiagonal = low.x <= high.x ? (high - low).Length() * 0.5f : 0.5f;
                kind.Radius = std::max(kind.Radius, halfDiagonal + part.Local.GetPosition().Length() + ((low + high) * 0.5f).Length());
            }
            if (!kind.Parts.empty())
            {
                m_groundKinds.push_back(std::move(kind));
            }
        }
    }
}

void TerrainComponent::FillGroundCell(int cellX, int cellZ, GroundCell& cell) const
{
    cell.Poses.assign(m_groundKinds.size(), {});
    const TerrainData& data = *m_data;
    const float size = data.GetSize();
    // The cell's own sequence: the same copies every time it comes back into reach
    uint32_t state = static_cast<uint32_t>(cellX) * 73856093u ^ static_cast<uint32_t>(cellZ) * 19349663u ^ 0x9E3779B9u;
    const auto next = [&state]()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (state >> 8) / 16777216.0f;
    };
    for (int i = 0; i < 4; i++)
    {
        next();
    }
    for (size_t k = 0; k < m_groundKinds.size(); k++)
    {
        const GroundKind& kind = m_groundKinds[k];
        const float expected = kind.Density * std::max(m_settings.GroundDetailDensity, 0.0f) * GroundCellSize * GroundCellSize;
        int count = static_cast<int>(expected);
        if (next() < expected - static_cast<float>(count))
        {
            count++;
        }
        count = std::min(count, 4096);
        for (int i = 0; i < count; i++)
        {
            // Every copy takes its random numbers whether it is kept or not, so a paint change elsewhere doesn't move it
            const float x = (static_cast<float>(cellX) + next()) * GroundCellSize;
            const float z = (static_cast<float>(cellZ) + next()) * GroundCellSize;
            const float keep = next();
            const float scaleRandom = next();
            const float yaw = next() * 6.2831853f;
            if (x < 0.0f || z < 0.0f || x >= size || z >= size)
            {
                continue;
            }
            const float gridX = x / data.CellSize;
            const float gridZ = z / data.CellSize;
            const int holeX = std::clamp(static_cast<int>(gridX), 0, data.Resolution - 1);
            const int holeZ = std::clamp(static_cast<int>(gridZ), 0, data.Resolution - 1);
            if (!data.Holes.empty() && data.Holes[static_cast<size_t>(holeZ) * data.Resolution + holeX] != 0)
            {
                continue;
            }
            // Fewer copies where the layer blends out, read like the terrain draws it so copies stay on the layer's outline
            if (keep >= data.GetDrawnLayerWeight(gridX, gridZ, kind.Layer))
            {
                continue;
            }
            const float scale = kind.ScaleMin + (kind.ScaleMax - kind.ScaleMin) * scaleRandom;
            const Math::Vector3 normal = data.SampleNormal(gridX, gridZ);
            const Math::Vector3 up = (Math::Vector3(0.0f, 1.0f, 0.0f) * (1.0f - kind.AlignToGround) + normal * kind.AlignToGround).GetNormal();
            const Math::Vector3 around(std::cos(yaw), 0.0f, std::sin(yaw));
            const Math::Vector3 right = (around - up * around.Dot(up)).GetNormal();
            const Math::Vector3 forward = right.Cross(up);
            Math::Matrix pose;
            const Math::Vector3 rows[3] = { right * scale, up * scale, forward * scale };
            for (int row = 0; row < 3; row++)
            {
                pose.data[row][0] = rows[row].x;
                pose.data[row][1] = rows[row].y;
                pose.data[row][2] = rows[row].z;
            }
            pose.SetPosition(Math::Vector3(x, data.SampleHeight(gridX, gridZ), z) - up * (kind.Sink * scale));
            cell.Poses[k].push_back(pose);
        }
    }
}

void TerrainComponent::QueueGroundDetails(const Math::Matrix& toWorld)
{
    m_groundMatrices.clear();
    if (!m_settings.GroundDetails || !HasData())
    {
        m_groundCells.clear();
        return;
    }
    const size_t signature = GroundDetailSignature();
    if (signature != m_groundSignature)
    {
        // Paint, heights or a material's list changed: every cell is filled again
        RebuildGroundKinds();
        m_groundCells.clear();
        m_groundSignature = signature;
    }
    // A model's meshes or materials changed (a material assigned to it): the kinds take the new ones, the cells keep their
    // places (they don't depend on the model)
    for (const GroundKind& kind : m_groundKinds)
    {
        if (ModelDrawHash(*kind.Model) != kind.ModelHash)
        {
            const size_t kinds = m_groundKinds.size();
            RebuildGroundKinds();
            if (m_groundKinds.size() != kinds)
            {
                m_groundCells.clear();
            }
            break;
        }
    }
    if (m_groundKinds.empty())
    {
        return;
    }

    const Math::Vector3 camera = Render::GetCameraPosition().Transform(toWorld.GetInverse());
    const float reach = std::max(m_settings.GroundDetailDistance, 1.0f);
    const auto key = [](int x, int z) { return (static_cast<int64_t>(x) << 32) | static_cast<uint32_t>(z); };
    // How far a cell's square is from the camera, on the ground plane
    const auto cellDistance = [&camera](int x, int z)
    {
        const float low[2] = { x * GroundCellSize, z * GroundCellSize };
        const float dx = std::max(std::max(low[0] - camera.x, 0.0f), camera.x - (low[0] + GroundCellSize));
        const float dz = std::max(std::max(low[1] - camera.z, 0.0f), camera.z - (low[1] + GroundCellSize));
        return std::sqrt(dx * dx + dz * dz);
    };
    // The pool: cells a cell beyond reach are given up, the ones coming into reach are filled below
    for (auto it = m_groundCells.begin(); it != m_groundCells.end();)
    {
        const int x = static_cast<int>(it->first >> 32);
        const int z = static_cast<int>(static_cast<uint32_t>(it->first & 0xFFFFFFFFu));
        it = cellDistance(x, z) > reach + GroundCellSize ? m_groundCells.erase(it) : std::next(it);
    }
    const int x0 = static_cast<int>(std::floor((camera.x - reach) / GroundCellSize));
    const int x1 = static_cast<int>(std::floor((camera.x + reach) / GroundCellSize));
    const int z0 = static_cast<int>(std::floor((camera.z - reach) / GroundCellSize));
    const int z1 = static_cast<int>(std::floor((camera.z + reach) / GroundCellSize));
    std::vector<GroundCell*> cells;
    for (int z = z0; z <= z1; z++)
    {
        for (int x = x0; x <= x1; x++)
        {
            if (cellDistance(x, z) >= reach)
            {
                continue;
            }
            GroundCell& cell = m_groundCells[key(x, z)];
            if (cell.Poses.size() != m_groundKinds.size())
            {
                FillGroundCell(x, z, cell);
            }
            cells.push_back(&cell);
        }
    }

    // This frame's copies, shrinking away over the last quarter of the reach, one range per kind and mesh part
    struct Range
    {
        int Kind;
        int Part;
        int Lod; // 0 = the part's mesh, otherwise Lods[Lod - 1]
        uint32_t First;
        uint32_t Count;
        Math::Vector3 Low;
        Math::Vector3 High;
    };
    std::vector<Range> ranges;
    const float fadeRange = reach * 0.25f;
    // Pixels per meter of size at 1 m distance, for the LODs' errors on screen
    const PerspectiveCamera* view = RenderManager::GetInstance()->GetCamera();
    const float viewHeight = RenderManager::GetInstance()->GetViewportSize().y;
    const float pixelsPerMeter = view && viewHeight > 0.0f ? viewHeight / (2.0f * std::tan(view->m_fov * 0.5f)) : 1000.0f;
    // A LOD is used while it moves the surface by less than this many pixels
    constexpr float LodPixelError = 1.0f;
    for (int k = 0; k < static_cast<int>(m_groundKinds.size()); k++)
    {
        const GroundKind& kind = m_groundKinds[k];
        for (int p = 0; p < static_cast<int>(kind.Parts.size()); p++)
        {
            const GroundKind::Part& part = kind.Parts[p];
            const int lodCount = static_cast<int>(part.Lods.size()) + 1;
            for (int lod = 0; lod < lodCount; lod++)
            {
                Range range{ k, p, lod, static_cast<uint32_t>(m_groundMatrices.size()), 0, Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX), Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX) };
                for (const GroundCell* cell : cells)
                {
                    for (const Math::Matrix& pose : cell->Poses[k])
                    {
                        const Math::Vector3 position = pose.GetPosition();
                        const float distance = (position - camera).Length();
                        if (distance >= reach)
                        {
                            continue;
                        }
                        // The coarsest LOD whose error is under a pixel at this copy's size and distance
                        int chosen = 0;
                        if (lodCount > 1)
                        {
                            const float scale = Math::Vector3(pose.data[0][0], pose.data[0][1], pose.data[0][2]).Length() * part.LocalScale;
                            const float metersPerPixel = std::max(distance, 0.01f) / pixelsPerMeter;
                            for (int l = 0; l < static_cast<int>(part.LodErrors.size()); l++)
                            {
                                if (part.LodErrors[l] * scale <= metersPerPixel * LodPixelError)
                                {
                                    chosen = l + 1;
                                }
                            }
                        }
                        if (chosen != lod)
                        {
                            continue;
                        }
                        const float fade = std::min((reach - distance) / fadeRange, 1.0f);
                        Math::Matrix faded = pose;
                        for (int row = 0; row < 3; row++)
                        {
                            for (int column = 0; column < 3; column++)
                            {
                                faded.data[row][column] *= fade;
                            }
                        }
                        const Math::Matrix world = part.Identity ? faded * toWorld : part.Local * faded * toWorld;
                        m_groundMatrices.push_back(world);
                        const Math::Vector3 at = world.GetPosition();
                        range.Low = Math::Vector3(std::min(range.Low.x, at.x), std::min(range.Low.y, at.y), std::min(range.Low.z, at.z));
                        range.High = Math::Vector3(std::max(range.High.x, at.x), std::max(range.High.y, at.y), std::max(range.High.z, at.z));
                    }
                }
                range.Count = static_cast<uint32_t>(m_groundMatrices.size()) - range.First;
                if (range.Count > 0)
                {
                    ranges.push_back(range);
                }
            }
        }
    }
    if (m_groundMatrices.empty())
    {
        return;
    }

    // One upload for every copy of the frame, the buffer only grows
    if (!m_groundBuffer || m_groundCapacity < m_groundMatrices.size())
    {
        uint32_t capacity = std::max<uint32_t>(m_groundCapacity, 4096);
        while (capacity < m_groundMatrices.size())
        {
            capacity *= 2;
        }
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = static_cast<UINT>(sizeof(Math::Matrix) * capacity);
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        m_groundBuffer.Reset();
        if (FAILED(Render::GetDevice()->CreateBuffer(&desc, nullptr, m_groundBuffer.GetAddressOf())))
        {
            m_groundCapacity = 0;
            m_groundMatrices.clear();
            return;
        }
        m_groundCapacity = capacity;
    }
    {
        LockedContext lockedContext = Render::GetContext();
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(lockedContext.GetContext()->Map(m_groundBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            m_groundMatrices.clear();
            return;
        }
        memcpy(mapped.pData, m_groundMatrices.data(), sizeof(Math::Matrix) * m_groundMatrices.size());
        lockedContext.GetContext()->Unmap(m_groundBuffer.Get(), 0);
    }
    auto* instanceManager = RenderManager::GetInstance()->GetInstanceManager();
    for (const Range& range : ranges)
    {
        const GroundKind& kind = m_groundKinds[range.Kind];
        const GroundKind::Part& part = kind.Parts[range.Part];
        const float pad = kind.Radius * kind.ScaleMax;
        InstanceManager::InstanceData data{};
        data.Buffer = m_groundBuffer;
        data.FirstInstance = range.First;
        data.CurrentInstanceCount = range.Count;
        data.MaxInstanceCount = range.Count;
        // The passes cull single copies with these
        data.Matrices = m_groundMatrices.data() + range.First;
        data.BoundsMin = range.Low - Math::Vector3(pad, pad, pad);
        data.BoundsMax = range.High + Math::Vector3(pad, pad, pad);
        data.CastShadows = kind.CastShadows;
        instanceManager->AddInstance(DrawableInstance{ range.Lod == 0 ? part.Mesh : part.Lods[range.Lod - 1], part.Material }, data);
    }
}

void TerrainComponent::Update(float deltaTime)
{
}

// ---- Queries

bool TerrainComponent::Raycast(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, float& distance, bool hitHoles) const
{
    if (!HasData())
    {
        return false;
    }
    const Math::Matrix toTerrain = GetTerrainToWorld().GetInverse();
    const Math::Vector3 o = origin.Transform(toTerrain);
    const Math::Vector3 d = direction.TransformNormal(toTerrain).GetNormal();
    float low, high;
    m_data->GetHeightRange(low, high);
    const float size = m_data->GetSize();
    const float boxMin[3] = { 0.0f, low - 0.5f, 0.0f };
    const float boxMax[3] = { size, high + 0.5f, size };
    const float rayOrigin[3] = { o.x, o.y, o.z };
    const float rayDirection[3] = { d.x, d.y, d.z };
    // Only the part of the ray inside the terrain's box is marched
    float tEnter = 0.0f;
    float tExit = maxDistance;
    for (int axis = 0; axis < 3; axis++)
    {
        if (std::fabs(rayDirection[axis]) < 1e-8f)
        {
            if (rayOrigin[axis] < boxMin[axis] || rayOrigin[axis] > boxMax[axis])
            {
                return false;
            }
            continue;
        }
        float t0 = (boxMin[axis] - rayOrigin[axis]) / rayDirection[axis];
        float t1 = (boxMax[axis] - rayOrigin[axis]) / rayDirection[axis];
        if (t0 > t1)
        {
            std::swap(t0, t1);
        }
        tEnter = std::max(tEnter, t0);
        tExit = std::min(tExit, t1);
        if (tEnter > tExit)
        {
            return false;
        }
    }

    const float cellSize = m_data->CellSize;
    auto below = [&](float t)
    {
        const Math::Vector3 p = o + d * t;
        const float cx = p.x / cellSize;
        const float cz = p.z / cellSize;
        if (cx < 0.0f || cz < 0.0f || cx > m_data->Resolution || cz > m_data->Resolution || (!hitHoles && m_data->IsHole(cx, cz)))
        {
            return false;
        }
        return p.y <= m_data->SampleHeight(cx, cz);
    };
    const float step = cellSize * 0.5f;
    float previous = tEnter;
    if (below(tEnter))
    {
        distance = tEnter;
        return true;
    }
    for (float t = tEnter + step;; t += step)
    {
        const float clampedT = std::min(t, tExit);
        if (below(clampedT))
        {
            float a = previous;
            float b = clampedT;
            for (int i = 0; i < 20; i++)
            {
                const float middle = (a + b) * 0.5f;
                (below(middle) ? b : a) = middle;
            }
            distance = b;
            return true;
        }
        previous = clampedT;
        if (clampedT >= tExit)
        {
            return false;
        }
    }
}

bool TerrainComponent::GetHeightAt(const Math::Vector3& worldPosition, float& height) const
{
    if (!HasData())
    {
        return false;
    }
    const Math::Vector3 local = WorldToTerrain(worldPosition);
    const float cx = local.x / m_data->CellSize;
    const float cz = local.z / m_data->CellSize;
    if (cx < 0.0f || cz < 0.0f || cx > m_data->Resolution || cz > m_data->Resolution || m_data->IsHole(cx, cz))
    {
        return false;
    }
    height = TerrainToWorld(Math::Vector3(local.x, m_data->SampleHeight(cx, cz), local.z)).y;
    return true;
}

Math::Vector3 TerrainComponent::GetNormalAt(const Math::Vector3& worldPosition) const
{
    if (!HasData())
    {
        return Math::Vector3(0.0f, 1.0f, 0.0f);
    }
    const Math::Vector3 local = WorldToTerrain(worldPosition);
    return m_data->SampleNormal(local.x / m_data->CellSize, local.z / m_data->CellSize).TransformNormal(GetTerrainToWorld()).GetNormal();
}

int TerrainComponent::GetLayerAt(const Math::Vector3& worldPosition) const
{
    if (!HasData())
    {
        return -1;
    }
    const Math::Vector3 local = WorldToTerrain(worldPosition);
    return m_data->GetDominantLayer(local.x / m_data->CellSize, local.z / m_data->CellSize);
}

float TerrainComponent::GetLayerWeightAt(const Math::Vector3& worldPosition, int layer) const
{
    if (!HasData())
    {
        return 0.0f;
    }
    const Math::Vector3 local = WorldToTerrain(worldPosition);
    return m_data->GetDrawnLayerWeight(local.x / m_data->CellSize, local.z / m_data->CellSize, layer);
}

bool TerrainComponent::IsHoleAt(const Math::Vector3& worldPosition) const
{
    if (!HasData())
    {
        return false;
    }
    const Math::Vector3 local = WorldToTerrain(worldPosition);
    return m_data->IsHole(local.x / m_data->CellSize, local.z / m_data->CellSize);
}

float TerrainComponent::GetHeightAtPosition(const Math::Vector3& terrainPosition) const
{
    if (!HasData())
    {
        return 0.0f;
    }
    return m_data->SampleHeight(terrainPosition.x / m_data->CellSize, terrainPosition.z / m_data->CellSize);
}

std::string TerrainComponent::GetLayerName(int layer) const
{
    if (layer < 0 || layer >= static_cast<int>(m_layers.size()))
    {
        return std::string();
    }
    if (m_layers[layer].Material)
    {
        return fs::path(m_layers[layer].Material->GetFilename()).stem().string();
    }
    return "Layer " + std::to_string(layer);
}

// ======================================================================================================================
// Save / load (settings in the scene, maps in the data file)

namespace
{
    Json::Array ToJson(const Math::Vector3& v) { return Json::Array{ v.x, v.y, v.z }; }
    Json::Array ToJson(const Math::Vector4& v) { return Json::Array{ v.x, v.y, v.z, v.w }; }

    float ReadFloat(const rapidjson::Value& object, const char* name, float fallback)
    {
        return object.HasMember(name) && object[name].IsNumber() ? object[name].GetFloat() : fallback;
    }
    int ReadInt(const rapidjson::Value& object, const char* name, int fallback)
    {
        return object.HasMember(name) && object[name].IsNumber() ? static_cast<int>(object[name].GetDouble()) : fallback;
    }
    bool ReadBool(const rapidjson::Value& object, const char* name, bool fallback)
    {
        return object.HasMember(name) && object[name].IsBool() ? object[name].GetBool() : fallback;
    }
    std::string ReadString(const rapidjson::Value& object, const char* name)
    {
        return object.HasMember(name) && object[name].IsString() ? object[name].GetString() : std::string();
    }
    Math::Vector3 ReadVector3(const rapidjson::Value& object, const char* name, const Math::Vector3& fallback)
    {
        if (!object.HasMember(name) || !object[name].IsArray() || object[name].Size() < 3)
        {
            return fallback;
        }
        const auto& a = object[name];
        return Math::Vector3(a[0].GetFloat(), a[1].GetFloat(), a[2].GetFloat());
    }
    template<typename T>
    std::shared_ptr<T> ReadResource(const rapidjson::Value& object, const char* name)
    {
        const std::string file = ReadString(object, name);
        if (file.empty() || file == "null")
        {
            return nullptr;
        }
        return ResourceManager::GetInstance()->GetResource<T>(file);
    }
}

Json::Object TerrainComponent::SaveComponent()
{
    Json::Object object;
    if (m_data && !m_data->File.empty())
    {
        object.emplace("DataFile", m_data->File.generic_string());
    }

    Json::Array layers;
    for (const TerrainLayer& layer : m_layers)
    {
        Json::Object l;
        l.emplace("Material", layer.Material ? layer.Material->GetFilename() : std::string());
        l.emplace("TileSize", layer.TileSize);
        l.emplace("HeightBlend", layer.HeightBlend);
        l.emplace("HeightOffset", layer.HeightOffset);
        l.emplace("NormalStrength", layer.NormalStrength);
        l.emplace("Triplanar", layer.Triplanar);
        l.emplace("TriplanarSteepness", layer.TriplanarSteepness);
        l.emplace("AOStrength", layer.AOStrength);
        l.emplace("UseRules", layer.UseRules);
        l.emplace("RuleHeightMin", layer.RuleHeightMin);
        l.emplace("RuleHeightMax", layer.RuleHeightMax);
        l.emplace("RuleSlopeMin", layer.RuleSlopeMin);
        l.emplace("RuleSlopeMax", layer.RuleSlopeMax);
        l.emplace("RuleFade", layer.RuleFade);
        l.emplace("RuleNoise", layer.RuleNoise);
        l.emplace("RuleStrength", layer.RuleStrength);
        layers.push_back(l);
    }
    object.emplace("Layers", layers);

    Json::Array grassTypes;
    for (const TerrainGrassType& grass : m_grassTypes)
    {
        Json::Object g;
        g.emplace("Name", grass.Name);
        g.emplace("Enabled", grass.Enabled);
        g.emplace("BaseColor", ToJson(grass.BaseColor));
        g.emplace("TipColor", ToJson(grass.TipColor));
        g.emplace("DryColor", ToJson(grass.DryColor));
        g.emplace("DryAmount", grass.DryAmount);
        g.emplace("HeightMin", grass.HeightMin);
        g.emplace("HeightMax", grass.HeightMax);
        g.emplace("Width", grass.Width);
        g.emplace("DistantThickness", grass.DistantThickness);
        g.emplace("Density", grass.Density);
        g.emplace("Clumping", grass.Clumping);
        g.emplace("ClumpSize", grass.ClumpSize);
        g.emplace("GroundTint", grass.GroundTint);
        g.emplace("Bend", grass.Bend);
        g.emplace("WindStrength", grass.WindStrength);
        g.emplace("WindSpeed", grass.WindSpeed);
        g.emplace("MaxDistance", grass.MaxDistance);
        g.emplace("Roughness", grass.Roughness);
        g.emplace("NormalBlend", grass.NormalBlend);
        g.emplace("Variation", grass.Variation);
        g.emplace("FieldVariation", grass.FieldVariation);
        g.emplace("Translucency", grass.Translucency);
        g.emplace("Roundness", grass.Roundness);
        g.emplace("FaceCamera", grass.FaceCamera);
        g.emplace("BladeDetail", grass.BladeDetail);
        g.emplace("BladeTexture", grass.BladeTexture ? grass.BladeTexture->GetFilename() : std::string());
        g.emplace("CastShadows", grass.CastShadows);
        g.emplace("Segments", grass.Segments);
        g.emplace("Layer", grass.Layer);
        g.emplace("LayerDensity", grass.LayerDensity);
        grassTypes.push_back(g);
    }
    object.emplace("GrassTypes", grassTypes);

    Json::Array details;
    for (const TerrainDetailType& detail : m_detailTypes)
    {
        Json::Object d;
        d.emplace("Model", detail.Model ? detail.Model->GetFilename() : std::string());
        d.emplace("Selected", detail.Selected);
        d.emplace("Density", detail.Density);
        d.emplace("MinSpacing", detail.MinSpacing);
        d.emplace("ScaleMin", detail.ScaleMin);
        d.emplace("ScaleMax", detail.ScaleMax);
        d.emplace("RandomYaw", detail.RandomYaw);
        d.emplace("AlignToNormal", detail.AlignToNormal);
        d.emplace("Sink", detail.Sink);
        d.emplace("SlopeMax", detail.SlopeMax);
        d.emplace("CullDistance", detail.CullDistance);
        d.emplace("Collision", static_cast<int>(detail.Collision));
        details.push_back(d);
    }
    object.emplace("DetailTypes", details);

    Json::Object settings;
    settings.emplace("HeightBlend", m_settings.HeightBlend);
    settings.emplace("MacroVariation", m_settings.MacroVariation);
    settings.emplace("FarStart", m_settings.FarStart);
    settings.emplace("FarRange", m_settings.FarRange);
    settings.emplace("FarScale", m_settings.FarScale);
    settings.emplace("LodDistance", m_settings.LodDistance);
    settings.emplace("CastShadows", m_settings.CastShadows);
    settings.emplace("Collision", m_settings.Collision);
    settings.emplace("WindDirection", m_settings.WindDirection);
    settings.emplace("UseSceneWind", m_settings.UseSceneWind);
    settings.emplace("GrassInteraction", m_settings.GrassInteraction);
    settings.emplace("GrassDistanceScale", m_settings.GrassDistanceScale);
    settings.emplace("GroundDetails", m_settings.GroundDetails);
    settings.emplace("GroundDetailDistance", m_settings.GroundDetailDistance);
    settings.emplace("GroundDetailDensity", m_settings.GroundDetailDensity);
    settings.emplace("ColorMapStrength", m_settings.ColorMapStrength);
    settings.emplace("ColorMapDistance", m_settings.ColorMapDistance);
    object.emplace("Settings", settings);
    object.emplace("ColorMap", m_colorMap ? m_colorMap->GetFilename() : std::string());

    object.emplace("Shader", m_shader ? m_shader->GetFilename() : std::string());
    Json::Object shaderTextures;
    for (const auto& [name, texture] : m_shaderTextures)
    {
        shaderTextures.emplace(name, texture ? texture->GetFilename() : std::string());
    }
    object.emplace("ShaderTextures", shaderTextures);
    Json::Object shaderParameters;
    for (const auto& [name, value] : m_shaderParameters)
    {
        shaderParameters.emplace(name, ToJson(value));
    }
    object.emplace("ShaderParameters", shaderParameters);
    return object;
}

void TerrainComponent::LoadComponent(const rapidjson::Value& object)
{
    m_layers.clear();
    if (object.HasMember("Layers") && object["Layers"].IsArray())
    {
        for (const auto& l : object["Layers"].GetArray())
        {
            TerrainLayer layer;
            layer.Material = ReadResource<DefaultMaterial>(l, "Material");
            layer.TileSize = ReadFloat(l, "TileSize", layer.TileSize);
            layer.HeightBlend = ReadFloat(l, "HeightBlend", layer.HeightBlend);
            layer.HeightOffset = ReadFloat(l, "HeightOffset", layer.HeightOffset);
            layer.NormalStrength = ReadFloat(l, "NormalStrength", layer.NormalStrength);
            layer.Triplanar = ReadBool(l, "Triplanar", layer.Triplanar);
            layer.TriplanarSteepness = ReadFloat(l, "TriplanarSteepness", layer.TriplanarSteepness);
            layer.AOStrength = ReadFloat(l, "AOStrength", layer.AOStrength);
            layer.UseRules = ReadBool(l, "UseRules", layer.UseRules);
            layer.RuleHeightMin = ReadFloat(l, "RuleHeightMin", layer.RuleHeightMin);
            layer.RuleHeightMax = ReadFloat(l, "RuleHeightMax", layer.RuleHeightMax);
            layer.RuleSlopeMin = ReadFloat(l, "RuleSlopeMin", layer.RuleSlopeMin);
            layer.RuleSlopeMax = ReadFloat(l, "RuleSlopeMax", layer.RuleSlopeMax);
            layer.RuleFade = ReadFloat(l, "RuleFade", layer.RuleFade);
            layer.RuleNoise = ReadFloat(l, "RuleNoise", layer.RuleNoise);
            layer.RuleStrength = ReadFloat(l, "RuleStrength", layer.RuleStrength);
            if (m_layers.size() < TerrainData::MaxLayers)
            {
                m_layers.push_back(layer);
            }
        }
    }
    else
    {
        // Scenes from before the terrain editor rewrite: four materials
        for (int i = 0; i < 4; i++)
        {
            const std::string name = "Material" + std::to_string(i);
            if (auto material = ReadResource<DefaultMaterial>(object, name.c_str()))
            {
                TerrainLayer layer;
                layer.Material = material;
                m_layers.push_back(layer);
            }
        }
    }

    m_grassTypes.clear();
    if (object.HasMember("GrassTypes") && object["GrassTypes"].IsArray())
    {
        for (const auto& g : object["GrassTypes"].GetArray())
        {
            TerrainGrassType grass;
            grass.Name = ReadString(g, "Name");
            grass.Enabled = ReadBool(g, "Enabled", grass.Enabled);
            grass.BaseColor = ReadVector3(g, "BaseColor", grass.BaseColor);
            grass.TipColor = ReadVector3(g, "TipColor", grass.TipColor);
            grass.DryColor = ReadVector3(g, "DryColor", grass.DryColor);
            grass.DryAmount = ReadFloat(g, "DryAmount", grass.DryAmount);
            grass.HeightMin = ReadFloat(g, "HeightMin", grass.HeightMin);
            grass.HeightMax = ReadFloat(g, "HeightMax", grass.HeightMax);
            grass.Width = ReadFloat(g, "Width", grass.Width);
            grass.DistantThickness = ReadFloat(g, "DistantThickness", grass.DistantThickness);
            grass.Density = ReadFloat(g, "Density", grass.Density);
            grass.Clumping = ReadFloat(g, "Clumping", grass.Clumping);
            grass.ClumpSize = ReadFloat(g, "ClumpSize", grass.ClumpSize);
            grass.GroundTint = ReadFloat(g, "GroundTint", grass.GroundTint);
            grass.Bend = ReadFloat(g, "Bend", grass.Bend);
            grass.WindStrength = ReadFloat(g, "WindStrength", grass.WindStrength);
            grass.WindSpeed = ReadFloat(g, "WindSpeed", grass.WindSpeed);
            grass.MaxDistance = ReadFloat(g, "MaxDistance", grass.MaxDistance);
            grass.Roughness = ReadFloat(g, "Roughness", grass.Roughness);
            grass.NormalBlend = ReadFloat(g, "NormalBlend", grass.NormalBlend);
            grass.Variation = ReadFloat(g, "Variation", grass.Variation);
            grass.FieldVariation = ReadFloat(g, "FieldVariation", grass.FieldVariation);
            grass.Translucency = ReadFloat(g, "Translucency", grass.Translucency);
            grass.Roundness = ReadFloat(g, "Roundness", grass.Roundness);
            grass.FaceCamera = ReadFloat(g, "FaceCamera", grass.FaceCamera);
            grass.BladeDetail = ReadFloat(g, "BladeDetail", grass.BladeDetail);
            grass.BladeTexture = ReadResource<Texture>(g, "BladeTexture");
            grass.CastShadows = ReadBool(g, "CastShadows", grass.CastShadows);
            grass.Segments = std::clamp(ReadInt(g, "Segments", grass.Segments), 1, 8);
            grass.Layer = ReadInt(g, "Layer", grass.Layer);
            grass.LayerDensity = ReadFloat(g, "LayerDensity", grass.LayerDensity);
            if (grass.Name.empty())
            {
                grass.Name = "Grass " + std::to_string(m_grassTypes.size());
            }
            if (m_grassTypes.size() < TerrainData::MaxGrassTypes)
            {
                m_grassTypes.push_back(grass);
            }
        }
    }

    m_detailTypes.clear();
    if (object.HasMember("DetailTypes") && object["DetailTypes"].IsArray())
    {
        for (const auto& d : object["DetailTypes"].GetArray())
        {
            TerrainDetailType detail;
            detail.Model = ReadResource<Model>(d, "Model");
            detail.Selected = ReadBool(d, "Selected", detail.Selected);
            detail.Density = ReadFloat(d, "Density", detail.Density);
            detail.MinSpacing = ReadFloat(d, "MinSpacing", detail.MinSpacing);
            detail.ScaleMin = ReadFloat(d, "ScaleMin", detail.ScaleMin);
            detail.ScaleMax = ReadFloat(d, "ScaleMax", detail.ScaleMax);
            detail.RandomYaw = ReadBool(d, "RandomYaw", detail.RandomYaw);
            detail.AlignToNormal = ReadFloat(d, "AlignToNormal", detail.AlignToNormal);
            detail.Sink = ReadFloat(d, "Sink", detail.Sink);
            detail.SlopeMax = ReadFloat(d, "SlopeMax", detail.SlopeMax);
            detail.CullDistance = ReadFloat(d, "CullDistance", detail.CullDistance);
            detail.Collision = static_cast<TerrainDetailType::CollisionShape>(std::clamp(ReadInt(d, "Collision", static_cast<int>(detail.Collision)), 0, 4));
            m_detailTypes.push_back(detail);
        }
    }

    if (object.HasMember("Settings") && object["Settings"].IsObject())
    {
        const auto& s = object["Settings"];
        m_settings.HeightBlend = ReadFloat(s, "HeightBlend", m_settings.HeightBlend);
        m_settings.MacroVariation = ReadFloat(s, "MacroVariation", m_settings.MacroVariation);
        m_settings.FarStart = ReadFloat(s, "FarStart", m_settings.FarStart);
        m_settings.FarRange = ReadFloat(s, "FarRange", m_settings.FarRange);
        m_settings.FarScale = ReadFloat(s, "FarScale", m_settings.FarScale);
        m_settings.LodDistance = ReadFloat(s, "LodDistance", m_settings.LodDistance);
        m_settings.CastShadows = ReadBool(s, "CastShadows", m_settings.CastShadows);
        m_settings.Collision = ReadBool(s, "Collision", m_settings.Collision);
        m_settings.WindDirection = ReadFloat(s, "WindDirection", m_settings.WindDirection);
        m_settings.UseSceneWind = ReadBool(s, "UseSceneWind", m_settings.UseSceneWind);
        m_settings.GrassInteraction = ReadBool(s, "GrassInteraction", m_settings.GrassInteraction);
        m_settings.GrassDistanceScale = ReadFloat(s, "GrassDistanceScale", m_settings.GrassDistanceScale);
        m_settings.GroundDetails = ReadBool(s, "GroundDetails", m_settings.GroundDetails);
        m_settings.GroundDetailDistance = ReadFloat(s, "GroundDetailDistance", m_settings.GroundDetailDistance);
        m_settings.GroundDetailDensity = ReadFloat(s, "GroundDetailDensity", m_settings.GroundDetailDensity);
        m_settings.ColorMapStrength = ReadFloat(s, "ColorMapStrength", m_settings.ColorMapStrength);
        m_settings.ColorMapDistance = ReadFloat(s, "ColorMapDistance", m_settings.ColorMapDistance);
    }
    m_colorMap = ReadResource<Texture>(object, "ColorMap");
    if (!m_colorMap)
    {
        // The old "world color texture"
        m_colorMap = ReadResource<Texture>(object, "WorldColorTexture");
        if (m_colorMap && !object.HasMember("Settings"))
        {
            m_settings.ColorMapStrength = 0.5f;
        }
    }

    m_shader = ReadResource<Shader>(object, "Shader");
    m_shaderTextures.clear();
    if (object.HasMember("ShaderTextures") && object["ShaderTextures"].IsObject())
    {
        for (auto it = object["ShaderTextures"].MemberBegin(); it != object["ShaderTextures"].MemberEnd(); ++it)
        {
            if (it->value.IsString() && it->value.GetStringLength() > 0)
            {
                m_shaderTextures[it->name.GetString()] = ResourceManager::GetInstance()->GetResource<Texture>(it->value.GetString());
            }
        }
    }
    m_shaderParameters.clear();
    if (object.HasMember("ShaderParameters") && object["ShaderParameters"].IsObject())
    {
        for (auto it = object["ShaderParameters"].MemberBegin(); it != object["ShaderParameters"].MemberEnd(); ++it)
        {
            if (it->value.IsArray() && it->value.Size() >= 4)
            {
                const auto& a = it->value;
                m_shaderParameters[it->name.GetString()] = Math::Vector4(a[0].GetFloat(), a[1].GetFloat(), a[2].GetFloat(), a[3].GetFloat());
            }
        }
    }

    // The maps: shared with a component that already has the file loaded (undo replaced this component), else read
    const std::string dataFile = ReadString(object, "DataFile");
    if (!dataFile.empty())
    {
        if (m_data && RegistryKey(m_data->File) == RegistryKey(dataFile))
        {
            return;
        }
        std::shared_ptr<TerrainData> data = TerrainData::Find(dataFile);
        if (!data)
        {
            data = std::make_shared<TerrainData>();
            if (data->Load(dataFile))
            {
                TerrainData::Register(data);
            }
            else
            {
                Logger::Warning("Terrain {}: its data file {} is missing, the terrain has to be created again", m_owner->GetName(), dataFile);
                data = nullptr;
            }
        }
        m_data = data;
        ReleasePhysics();
        m_detailBatchVersion = ~0u;
    }
    else if (!object.HasMember("Layers"))
    {
        LoadLegacyTerrain();
    }
}

// Terrains from before the rewrite: Models/UserTerrain.terrain, 128 m chunks of 129 x 129 heights at 1 m
void TerrainComponent::LoadLegacyTerrain()
{
    const fs::path path = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Model>().Folder / "UserTerrain.terrain";
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
    {
        return;
    }
    uint32_t version = 0;
    float terrainSize = 0.0f, blurRadius = 0.0f, blurSigma = 0.0f;
    int resolution = 0;
    uint64_t chunkCount = 0;
    if (!ReadPod(in, version) || version != 3 || !ReadPod(in, terrainSize) || !ReadPod(in, resolution) || !ReadPod(in, blurRadius) ||
        !ReadPod(in, blurSigma) || !ReadPod(in, chunkCount) || chunkCount == 0 || chunkCount > 4096)
    {
        return;
    }
    const int width = static_cast<int>(std::lround(std::sqrt(static_cast<double>(chunkCount))));
    if (width * width != static_cast<int>(chunkCount))
    {
        return;
    }
    auto data = std::make_shared<TerrainData>();
    data->Create(width * 128, 1.0f, 0.0f);
    for (uint64_t i = 0; i < chunkCount; i++)
    {
        uint16_t cx = 0, cz = 0;
        uint64_t heightCount = 0;
        if (!ReadPod(in, cx) || !ReadPod(in, cz) || !ReadPod(in, heightCount) || heightCount != 129 * 129)
        {
            Logger::Warning("Terrain {}: the old terrain file couldn't be read completely", m_owner->GetName());
            return;
        }
        std::vector<float> heights(heightCount);
        in.read(reinterpret_cast<char*>(heights.data()), heightCount * sizeof(float));
        uint64_t normalCount = 0;
        ReadPod(in, normalCount);
        in.seekg(normalCount * sizeof(uint32_t), std::ios::cur);
        for (int dz = 0; dz <= 128; dz++)
        {
            for (int dx = 0; dx <= 128; dx++)
            {
                const int x = cx * 128 + dx;
                const int z = cz * 128 + dz;
                if (x <= data->Resolution && z <= data->Resolution)
                {
                    data->Heights[static_cast<size_t>(z) * data->VertexCount() + x] = heights[dz * 129 + dx];
                }
            }
        }
    }
    data->AllChanged();
    data->File = TerrainData::MakeUniqueFile(m_owner->GetName());
    SetData(data);
    Logger::Warning("Terrain {}: converted the old terrain file, it is saved as {} with the scene", m_owner->GetName(), data->File.generic_string());
}
