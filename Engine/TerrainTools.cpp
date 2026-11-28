#include "TerrainTools.h"
#include <climits>
#include "Texture.h"
#include "iRender.h"
#include "DeviceResources.h"
#include "Logger.h"
#include <d3d11.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <numeric>
#include <random>
#include <execution>

namespace fs = std::filesystem;

namespace
{
    // Seeded 2D gradient noise, -1..1
    class Noise2D
    {
    public:
        explicit Noise2D(int seed)
        {
            std::iota(m_permutation.begin(), m_permutation.begin() + 256, 0);
            std::mt19937 random(static_cast<uint32_t>(seed) * 2654435761u + 12345u);
            std::shuffle(m_permutation.begin(), m_permutation.begin() + 256, random);
            for (int i = 0; i < 256; i++)
            {
                m_permutation[256 + i] = m_permutation[i];
            }
        }

        float Sample(float x, float y) const
        {
            const int xi = static_cast<int>(std::floor(x));
            const int yi = static_cast<int>(std::floor(y));
            const float xf = x - xi;
            const float yf = y - yi;
            const float u = Fade(xf);
            const float v = Fade(yf);
            const int X = xi & 255;
            const int Y = yi & 255;
            const int aa = m_permutation[m_permutation[X] + Y];
            const int ab = m_permutation[m_permutation[X] + Y + 1];
            const int ba = m_permutation[m_permutation[X + 1] + Y];
            const int bb = m_permutation[m_permutation[X + 1] + Y + 1];
            const float x1 = Lerp(Gradient(aa, xf, yf), Gradient(ba, xf - 1.0f, yf), u);
            const float x2 = Lerp(Gradient(ab, xf, yf - 1.0f), Gradient(bb, xf - 1.0f, yf - 1.0f), u);
            return Lerp(x1, x2, v) * 1.4142f;
        }

    private:
        static float Fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
        static float Lerp(float a, float b, float t) { return a + (b - a) * t; }
        static float Gradient(int hash, float x, float y)
        {
            switch (hash & 7)
            {
            case 0: return x + y;
            case 1: return -x + y;
            case 2: return x - y;
            case 3: return -x - y;
            case 4: return x;
            case 5: return -x;
            case 6: return y;
            default: return -y;
            }
        }
        std::array<int, 512> m_permutation{};
    };

    float SmoothStep(float edge0, float edge1, float x)
    {
        const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }
}

void TerrainTools::GenerateNoise(TerrainData& data, const NoiseSettings& settings)
{
    if (!data.IsValid())
    {
        return;
    }
    const Noise2D noise(settings.Seed);
    const Noise2D warpNoise(settings.Seed + 101);
    const int vertices = data.VertexCount();
    const float size = data.GetSize();
    const float frequency = 1.0f / std::max(settings.FeatureSize, 1.0f);
    std::vector<float> values(static_cast<size_t>(vertices) * vertices);
    std::vector<int> rows(vertices);
    std::iota(rows.begin(), rows.end(), 0);

    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int z)
    {
        for (int x = 0; x < vertices; x++)
        {
            float px = x * data.CellSize * frequency;
            float pz = z * data.CellSize * frequency;
            // Domain warp: offset the sample point by another noise
            if (settings.Warp > 0.0f)
            {
                const float wx = warpNoise.Sample(px * 0.7f + 3.1f, pz * 0.7f + 7.7f);
                const float wz = warpNoise.Sample(px * 0.7f + 11.3f, pz * 0.7f + 1.9f);
                px += wx * settings.Warp;
                pz += wz * settings.Warp;
            }
            float amplitude = 1.0f;
            float total = 0.0f;
            float smooth = 0.0f;
            float ridged = 0.0f;
            float weight = 1.0f;
            float fx = px, fz = pz;
            for (int octave = 0; octave < settings.Octaves; octave++)
            {
                const float n = noise.Sample(fx, fz);
                smooth += n * amplitude;
                // Ridged: sharp creases where the noise crosses zero, finer octaves weighted by the coarser ridges
                float r = 1.0f - std::fabs(n);
                r *= r;
                ridged += r * amplitude * weight;
                weight = std::clamp(r * 1.5f, 0.0f, 1.0f);
                total += amplitude;
                amplitude *= settings.Roughness;
                // Rotated octaves hide the grid
                const float rx = fx * 1.6f - fz * 1.2f;
                const float rz = fx * 1.2f + fz * 1.6f;
                fx = rx + 17.13f;
                fz = rz + 5.71f;
            }
            smooth = smooth / total * 0.5f + 0.5f;
            ridged = ridged / total;
            float h = smooth + (ridged - smooth) * settings.Ridges;
            h = std::clamp(h, 0.0f, 1.0f);
            h = std::pow(h, std::max(settings.Valleys, 0.1f));
            if (settings.Terraces > 0.0f)
            {
                const float steps = 12.0f;
                const float stepped = std::floor(h * steps) / steps;
                const float t = SmoothStep(0.0f, 1.0f, (h * steps - std::floor(h * steps)));
                const float terraced = stepped + t * t * t / steps;
                h += (terraced - h) * settings.Terraces;
            }
            if (settings.FalloffEdges > 0.0f)
            {
                const float u = x / static_cast<float>(vertices - 1) * 2.0f - 1.0f;
                const float v = z / static_cast<float>(vertices - 1) * 2.0f - 1.0f;
                const float edge = std::max(std::fabs(u), std::fabs(v));
                h *= 1.0f - SmoothStep(1.0f - settings.FalloffEdges, 1.0f, edge);
            }
            values[static_cast<size_t>(z) * vertices + x] = h;
        }
    });

    for (size_t i = 0; i < values.size(); i++)
    {
        const float h = values[i] * settings.Height;
        data.Heights[i] = settings.Add ? data.Heights[i] + h : h;
    }
    (void)size;
    data.HeightsChanged({ 0, 0, vertices, vertices });
    data.PhysicsChanged({ 0, 0, vertices, vertices });
}

void TerrainTools::Erode(TerrainData& data, const ErosionSettings& settings, TerrainRect cells)
{
    if (!data.IsValid())
    {
        return;
    }
    const int vertices = data.VertexCount();
    const int resolution = data.Resolution;
    if (cells.IsEmpty())
    {
        cells = { 0, 0, resolution, resolution };
    }
    cells = cells.Clamped(resolution, resolution);
    if (cells.IsEmpty())
    {
        return;
    }
    std::vector<float>& heights = data.Heights;
    // Heights scaled to cell units so the constants don't depend on the cell size
    const float toCells = 1.0f / data.CellSize;

    // Erosion brush: weights of the vertices within the radius
    struct BrushPoint { int dx, dz; float weight; };
    std::vector<BrushPoint> brush;
    float weightSum = 0.0f;
    const int radius = std::max(settings.Radius, 1);
    for (int dz = -radius; dz <= radius; dz++)
    {
        for (int dx = -radius; dx <= radius; dx++)
        {
            const float d = std::sqrt(static_cast<float>(dx * dx + dz * dz));
            if (d <= radius)
            {
                const float w = 1.0f - d / radius;
                brush.push_back({ dx, dz, w });
                weightSum += w;
            }
        }
    }
    for (BrushPoint& point : brush)
    {
        point.weight /= weightSum;
    }

    auto heightAndGradient = [&](float px, float pz, float& gx, float& gz)
    {
        const int x = std::clamp(static_cast<int>(px), 0, resolution - 1);
        const int z = std::clamp(static_cast<int>(pz), 0, resolution - 1);
        const float u = px - x;
        const float v = pz - z;
        const float h00 = heights[static_cast<size_t>(z) * vertices + x] * toCells;
        const float h10 = heights[static_cast<size_t>(z) * vertices + x + 1] * toCells;
        const float h01 = heights[static_cast<size_t>(z + 1) * vertices + x] * toCells;
        const float h11 = heights[static_cast<size_t>(z + 1) * vertices + x + 1] * toCells;
        gx = (h10 - h00) * (1.0f - v) + (h11 - h01) * v;
        gz = (h01 - h00) * (1.0f - u) + (h11 - h10) * u;
        return h00 * (1 - u) * (1 - v) + h10 * u * (1 - v) + h01 * (1 - u) * v + h11 * u * v;
    };

    std::mt19937 random(static_cast<uint32_t>(settings.Seed) * 7919u + 1u);
    std::uniform_real_distribution<float> spawnX(static_cast<float>(cells.X0), static_cast<float>(cells.X1) - 0.001f);
    std::uniform_real_distribution<float> spawnZ(static_cast<float>(cells.Z0), static_cast<float>(cells.Z1) - 0.001f);

    for (int droplet = 0; droplet < settings.Droplets; droplet++)
    {
        float px = spawnX(random);
        float pz = spawnZ(random);
        float dirX = 0.0f, dirZ = 0.0f;
        float speed = 1.0f;
        float water = 1.0f;
        float sediment = 0.0f;
        for (int step = 0; step < settings.MaxSteps; step++)
        {
            const int cellX = static_cast<int>(px);
            const int cellZ = static_cast<int>(pz);
            const float u = px - cellX;
            const float v = pz - cellZ;
            float gx, gz;
            const float height = heightAndGradient(px, pz, gx, gz);
            dirX = dirX * settings.Inertia - gx * (1.0f - settings.Inertia);
            dirZ = dirZ * settings.Inertia - gz * (1.0f - settings.Inertia);
            const float length = std::sqrt(dirX * dirX + dirZ * dirZ);
            if (length < 1e-6f)
            {
                break;
            }
            dirX /= length;
            dirZ /= length;
            px += dirX;
            pz += dirZ;
            if (px < cells.X0 || pz < cells.Z0 || px >= cells.X1 || pz >= cells.Z1 || px < 0.0f || pz < 0.0f || px >= resolution || pz >= resolution)
            {
                break;
            }
            float ngx, ngz;
            const float newHeight = heightAndGradient(px, pz, ngx, ngz);
            const float deltaHeight = newHeight - height;
            const float capacity = std::max(-deltaHeight * speed * water * settings.Capacity, settings.MinCapacity);

            if (sediment > capacity || deltaHeight > 0.0f)
            {
                // Uphill: fill the pit behind, else drop part of the extra sediment, bilinear on the old cell
                const float amount = deltaHeight > 0.0f ? std::min(deltaHeight, sediment) : (sediment - capacity) * settings.Deposition;
                sediment -= amount;
                const float a = amount * data.CellSize;
                heights[static_cast<size_t>(cellZ) * vertices + cellX] += a * (1 - u) * (1 - v);
                heights[static_cast<size_t>(cellZ) * vertices + cellX + 1] += a * u * (1 - v);
                heights[static_cast<size_t>(cellZ + 1) * vertices + cellX] += a * (1 - u) * v;
                heights[static_cast<size_t>(cellZ + 1) * vertices + cellX + 1] += a * u * v;
            }
            else
            {
                // Erode around the old position, never deeper than the height difference
                const float amount = std::min((capacity - sediment) * settings.Erosion, -deltaHeight);
                for (const BrushPoint& point : brush)
                {
                    const int x = cellX + point.dx;
                    const int z = cellZ + point.dz;
                    if (x < 0 || z < 0 || x > resolution || z > resolution)
                    {
                        continue;
                    }
                    const float take = amount * point.weight;
                    heights[static_cast<size_t>(z) * vertices + x] -= take * data.CellSize;
                    sediment += take;
                }
            }
            speed = std::sqrt(std::max(speed * speed + deltaHeight * -settings.Gravity, 0.0f));
            water *= 1.0f - settings.Evaporation;
        }
    }
    const TerrainRect changed = cells.Expanded(radius + 2).Clamped(vertices, vertices);
    data.HeightsChanged(changed);
    if (settings.UpdatePhysics)
    {
        data.PhysicsChanged(changed);
    }
}

void TerrainTools::ApplyLayerRules(TerrainData& data, const std::vector<TerrainLayer>& layers, TerrainRect cells, int seed)
{
    if (!data.IsValid())
    {
        return;
    }
    if (cells.IsEmpty())
    {
        cells = { 0, 0, data.Resolution, data.Resolution };
    }
    cells = cells.Clamped(data.Resolution, data.Resolution);
    const Noise2D noise(seed);
    const int layerCount = std::min(static_cast<int>(layers.size()), TerrainData::MaxLayers);
    auto ruleFade = [](float value, float low, float high, float fade)
    {
        const float outside = std::max(std::max(low - value, value - high), 0.0f);
        return std::clamp(1.0f - outside / std::max(fade, 0.001f), 0.0f, 1.0f);
    };
    std::vector<int> rows(cells.Z1 - cells.Z0);
    std::iota(rows.begin(), rows.end(), cells.Z0);
    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int z)
    {
        for (int x = cells.X0; x < cells.X1; x++)
        {
            const float cx = x + 0.5f;
            const float cz = z + 0.5f;
            const float height = data.SampleHeight(cx, cz);
            const float slope = std::acos(std::clamp(data.SampleNormal(cx, cz).y, -1.0f, 1.0f)) * 57.29578f;
            const size_t i = static_cast<size_t>(z) * data.Resolution + x;
            float weights[TerrainData::MaxLayers];
            UnpackWeights(data.Splat[0][i], data.Splat[1][i], weights);
            const float wobble = noise.Sample(cx * data.CellSize * 0.05f, cz * data.CellSize * 0.05f) * 0.7f +
                noise.Sample(cx * data.CellSize * 0.21f + 40.0f, cz * data.CellSize * 0.21f) * 0.3f;
            for (int layer = 0; layer < layerCount; layer++)
            {
                const TerrainLayer& rule = layers[layer];
                if (!rule.UseRules)
                {
                    continue;
                }
                const float shift = wobble * rule.RuleNoise * rule.RuleFade * 2.0f;
                const float coverage = ruleFade(height + shift, rule.RuleHeightMin, rule.RuleHeightMax, rule.RuleFade) *
                    ruleFade(slope + shift, rule.RuleSlopeMin, rule.RuleSlopeMax, rule.RuleFade) * std::clamp(rule.RuleStrength, 0.0f, 1.0f);
                if (coverage > 0.0f)
                {
                    PaintLayer(weights, layer, 1.0f, coverage);
                }
            }
            PackWeights(weights, data.Splat[0][i], data.Splat[1][i]);
        }
    });
    data.PaintChanged(cells);
}

namespace
{
    void ResampleInto(TerrainData& data, const std::vector<float>& source, int width, int height, float heightScale, float baseHeight)
    {
        const int vertices = data.VertexCount();
        for (int z = 0; z < vertices; z++)
        {
            for (int x = 0; x < vertices; x++)
            {
                const float fx = x / static_cast<float>(vertices - 1) * (width - 1);
                const float fz = z / static_cast<float>(vertices - 1) * (height - 1);
                const int x0 = std::min(static_cast<int>(fx), width - 1);
                const int z0 = std::min(static_cast<int>(fz), height - 1);
                const int x1 = std::min(x0 + 1, width - 1);
                const int z1 = std::min(z0 + 1, height - 1);
                const float tx = fx - x0;
                const float tz = fz - z0;
                const float a = source[static_cast<size_t>(z0) * width + x0] + (source[static_cast<size_t>(z0) * width + x1] - source[static_cast<size_t>(z0) * width + x0]) * tx;
                const float b = source[static_cast<size_t>(z1) * width + x0] + (source[static_cast<size_t>(z1) * width + x1] - source[static_cast<size_t>(z1) * width + x0]) * tx;
                data.Heights[static_cast<size_t>(z) * vertices + x] = baseHeight + (a + (b - a) * tz) * heightScale;
            }
        }
        data.HeightsChanged({ 0, 0, vertices, vertices });
        data.PhysicsChanged({ 0, 0, vertices, vertices });
    }

    float HalfToFloat(uint16_t h)
    {
        const uint32_t sign = (h >> 15) & 1;
        const uint32_t exponent = (h >> 10) & 0x1F;
        const uint32_t mantissa = h & 0x3FF;
        float value;
        if (exponent == 0)
            value = std::ldexp(static_cast<float>(mantissa), -24);
        else if (exponent == 31)
            value = mantissa ? NAN : INFINITY;
        else
            value = std::ldexp(static_cast<float>(mantissa | 0x400), static_cast<int>(exponent) - 25);
        return sign ? -value : value;
    }
}

bool TerrainTools::ImportHeightTexture(TerrainData& data, Texture& texture, float heightScale, float baseHeight)
{
    ID3D11Texture2D* source = texture.GetTexture().Get();
    if (!data.IsValid() || !source)
    {
        return false;
    }
    D3D11_TEXTURE2D_DESC desc;
    source->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    if (FAILED(Render::GetDevice()->CreateTexture2D(&stagingDesc, nullptr, staging.GetAddressOf())))
    {
        Logger::Error("Terrain import: could not read {}", texture.GetFilename());
        return false;
    }
    auto locked = Render::GetContext();
    ID3D11DeviceContext* context = locked.GetContext();
    context->CopyResource(staging.Get(), source);
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        Logger::Error("Terrain import: could not read {}", texture.GetFilename());
        return false;
    }
    std::vector<float> values(static_cast<size_t>(desc.Width) * desc.Height);
    bool eightBit = false;
    bool supported = true;
    for (UINT y = 0; y < desc.Height && supported; y++)
    {
        const uint8_t* row = static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
        for (UINT x = 0; x < desc.Width; x++)
        {
            float v = 0.0f;
            switch (desc.Format)
            {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                v = row[x * 4 + 1] / 255.0f; // Green sits in the same byte for RGBA and BGRA, height maps are grey
                eightBit = true;
                break;
            case DXGI_FORMAT_R8_UNORM:
                v = row[x] / 255.0f;
                eightBit = true;
                break;
            case DXGI_FORMAT_R16_UNORM:
                v = reinterpret_cast<const uint16_t*>(row)[x] / 65535.0f;
                break;
            case DXGI_FORMAT_R16G16B16A16_UNORM:
                v = reinterpret_cast<const uint16_t*>(row)[x * 4] / 65535.0f;
                break;
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
                v = HalfToFloat(reinterpret_cast<const uint16_t*>(row)[x * 4]);
                break;
            case DXGI_FORMAT_R16_FLOAT:
                v = HalfToFloat(reinterpret_cast<const uint16_t*>(row)[x]);
                break;
            case DXGI_FORMAT_R32_FLOAT:
                v = reinterpret_cast<const float*>(row)[x];
                break;
            case DXGI_FORMAT_R32G32B32A32_FLOAT:
                v = reinterpret_cast<const float*>(row)[x * 4];
                break;
            case DXGI_FORMAT_R32G32B32_FLOAT:
                v = reinterpret_cast<const float*>(row)[x * 3];
                break;
            default:
                supported = false;
                break;
            }
            values[static_cast<size_t>(y) * desc.Width + x] = v;
        }
    }
    context->Unmap(staging.Get(), 0);
    if (!supported)
    {
        Logger::Error("Terrain import: {} has a pixel format the importer doesn't read ({})", texture.GetFilename(), static_cast<int>(desc.Format));
        return false;
    }
    // 256 levels make visible steps, two small blurs round them off
    if (eightBit)
    {
        std::vector<float> blurred(values.size());
        const int w = static_cast<int>(desc.Width);
        const int h = static_cast<int>(desc.Height);
        for (int pass = 0; pass < 2; pass++)
        {
            for (int y = 0; y < h; y++)
            {
                for (int x = 0; x < w; x++)
                {
                    float sum = 0.0f;
                    for (int dy = -1; dy <= 1; dy++)
                    {
                        for (int dx = -1; dx <= 1; dx++)
                        {
                            sum += values[static_cast<size_t>(std::clamp(y + dy, 0, h - 1)) * w + std::clamp(x + dx, 0, w - 1)];
                        }
                    }
                    blurred[static_cast<size_t>(y) * w + x] = sum / 9.0f;
                }
            }
            values.swap(blurred);
        }
    }
    ResampleInto(data, values, desc.Width, desc.Height, heightScale, baseHeight);
    return true;
}

bool TerrainTools::ImportRaw16(TerrainData& data, const fs::path& file, float heightScale, float baseHeight)
{
    std::error_code error;
    const uintmax_t bytes = fs::file_size(file, error);
    if (error || bytes < 8)
    {
        Logger::Error("Terrain import: could not read {}", file.string());
        return false;
    }
    const int size = static_cast<int>(std::lround(std::sqrt(static_cast<double>(bytes / 2))));
    if (static_cast<uintmax_t>(size) * size * 2 != bytes)
    {
        Logger::Error("Terrain import: {} isn't a square 16 bit raw height map ({} bytes)", file.string(), bytes);
        return false;
    }
    std::ifstream in(file, std::ios::binary);
    std::vector<uint16_t> raw(static_cast<size_t>(size) * size);
    in.read(reinterpret_cast<char*>(raw.data()), raw.size() * 2);
    if (!in)
    {
        Logger::Error("Terrain import: could not read {}", file.string());
        return false;
    }
    std::vector<float> values(raw.size());
    for (size_t i = 0; i < raw.size(); i++)
    {
        values[i] = raw[i] / 65535.0f;
    }
    ResampleInto(data, values, size, size, heightScale, baseHeight);
    return true;
}

bool TerrainTools::ExportRaw16(const TerrainData& data, const fs::path& file, float& minHeight, float& maxHeight)
{
    if (!data.IsValid())
    {
        return false;
    }
    const auto [low, high] = std::minmax_element(data.Heights.begin(), data.Heights.end());
    minHeight = *low;
    maxHeight = *high;
    const float range = std::max(maxHeight - minHeight, 0.0001f);
    std::vector<uint16_t> raw(data.Heights.size());
    for (size_t i = 0; i < raw.size(); i++)
    {
        raw[i] = static_cast<uint16_t>(std::lround(std::clamp((data.Heights[i] - minHeight) / range, 0.0f, 1.0f) * 65535.0f));
    }
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(raw.data()), raw.size() * 2);
    return static_cast<bool>(out);
}

std::shared_ptr<TerrainData> TerrainTools::Resample(const TerrainData& source, int resolution)
{
    auto data = std::make_shared<TerrainData>();
    data->Create(resolution, source.GetSize() / static_cast<float>(std::max(resolution, 1)), 0.0f);
    const int vertices = data->VertexCount();
    const float toSource = static_cast<float>(source.Resolution) / static_cast<float>(data->Resolution);
    for (int z = 0; z < vertices; z++)
    {
        for (int x = 0; x < vertices; x++)
        {
            // Bilinear, not the triangles: smoother when the grid gets finer
            const float sx = x * toSource;
            const float sz = z * toSource;
            const int x0 = std::min(static_cast<int>(sx), source.Resolution);
            const int z0 = std::min(static_cast<int>(sz), source.Resolution);
            const float fx = sx - x0;
            const float fz = sz - z0;
            const float a = source.GetHeight(x0, z0) + (source.GetHeight(x0 + 1, z0) - source.GetHeight(x0, z0)) * fx;
            const float b = source.GetHeight(x0, z0 + 1) + (source.GetHeight(x0 + 1, z0 + 1) - source.GetHeight(x0, z0 + 1)) * fx;
            data->Heights[static_cast<size_t>(z) * vertices + x] = a + (b - a) * fz;
        }
    }
    for (int z = 0; z < data->Resolution; z++)
    {
        for (int x = 0; x < data->Resolution; x++)
        {
            const int sx = std::min(static_cast<int>((x + 0.5f) * toSource), source.Resolution - 1);
            const int sz = std::min(static_cast<int>((z + 0.5f) * toSource), source.Resolution - 1);
            const size_t from = static_cast<size_t>(sz) * source.Resolution + sx;
            const size_t to = static_cast<size_t>(z) * data->Resolution + x;
            data->Splat[0][to] = source.Splat[0][from];
            data->Splat[1][to] = source.Splat[1][from];
            data->Holes[to] = source.Holes[from];
            data->Grass[to] = source.Grass[from];
        }
    }
    data->Details = source.Details;
    data->File = source.File;
    data->AllChanged();
    return data;
}

// ---- Segments

int TerrainTools::GetSegmentsPerSide(const TerrainData& data)
{
    return (data.Resolution + SegmentCells - 1) / SegmentCells;
}

bool TerrainTools::SegmentExists(const TerrainData& data, int sx, int sz)
{
    const int segments = GetSegmentsPerSide(data);
    if (sx < 0 || sz < 0 || sx >= segments || sz >= segments || !data.IsValid())
    {
        return false;
    }
    const int x1 = std::min((sx + 1) * SegmentCells, data.Resolution);
    const int z1 = std::min((sz + 1) * SegmentCells, data.Resolution);
    for (int z = sz * SegmentCells; z < z1; z++)
    {
        const uint8_t* row = &data.Holes[static_cast<size_t>(z) * data.Resolution];
        for (int x = sx * SegmentCells; x < x1; x++)
        {
            if (row[x] == 0)
            {
                return true;
            }
        }
    }
    return false;
}

int TerrainTools::CountSegments(const TerrainData& data)
{
    int count = 0;
    const int segments = GetSegmentsPerSide(data);
    for (int sz = 0; sz < segments; sz++)
    {
        for (int sx = 0; sx < segments; sx++)
        {
            count += SegmentExists(data, sx, sz) ? 1 : 0;
        }
    }
    return count;
}

namespace
{
    // A copy of the terrain on a new square grid of side cells whose corner is at (offsetX, offsetZ) cells of the old
    // one. Cells outside the old grid are holes, heights there continue the old edge
    std::shared_ptr<TerrainData> Reframe(const TerrainData& source, int offsetX, int offsetZ, int side)
    {
        auto data = std::make_shared<TerrainData>();
        data->Create(side, source.CellSize, 0.0f);
        const int vertices = data->VertexCount();
        for (int z = 0; z < vertices; z++)
        {
            for (int x = 0; x < vertices; x++)
            {
                data->Heights[static_cast<size_t>(z) * vertices + x] = source.GetHeight(x + offsetX, z + offsetZ);
            }
        }
        for (int z = 0; z < data->Resolution; z++)
        {
            for (int x = 0; x < data->Resolution; x++)
            {
                const size_t to = static_cast<size_t>(z) * data->Resolution + x;
                const int sx = x + offsetX, sz = z + offsetZ;
                if (sx < 0 || sz < 0 || sx >= source.Resolution || sz >= source.Resolution)
                {
                    data->Holes[to] = 255; // Like the hole brush: the GPU reads the map as 0..1
                    continue;
                }
                const size_t from = static_cast<size_t>(sz) * source.Resolution + sx;
                data->Splat[0][to] = source.Splat[0][from];
                data->Splat[1][to] = source.Splat[1][from];
                data->Holes[to] = source.Holes[from];
                data->Grass[to] = source.Grass[from];
            }
        }
        // Painted meshes keep their place in the world: terrain space moved with the corner
        const Math::Vector3 move(-offsetX * source.CellSize, 0.0f, -offsetZ * source.CellSize);
        const float size = data->GetSize();
        for (const auto& [model, poses] : source.Details)
        {
            auto& out = data->Details[model];
            for (Math::Matrix pose : poses)
            {
                const Math::Vector3 p = pose.GetPosition() + move;
                if (p.x >= 0.0f && p.z >= 0.0f && p.x <= size && p.z <= size)
                {
                    pose.SetPosition(p);
                    out.push_back(pose);
                }
            }
        }
        data->File = source.File;
        return data;
    }
}

std::shared_ptr<TerrainData> TerrainTools::AddSegment(const TerrainData& source, int sx, int sz, int& shiftX, int& shiftZ, int maxCells)
{
    shiftX = shiftZ = 0;
    if (!source.IsValid() || SegmentExists(source, sx, sz))
    {
        return nullptr;
    }
    const int segments = GetSegmentsPerSide(source);
    const int minX = std::min(0, sx), minZ = std::min(0, sz);
    const int maxX = std::max(segments - 1, sx), maxZ = std::max(segments - 1, sz);
    const int side = std::max(maxX - minX + 1, maxZ - minZ + 1) * SegmentCells;
    if (side > maxCells)
    {
        return nullptr;
    }
    shiftX = minX;
    shiftZ = minZ;
    auto data = Reframe(source, minX * SegmentCells, minZ * SegmentCells, side);

    // The new segment in the new grid, and which of its sides touch an existing segment (old coordinates)
    const int S = SegmentCells;
    const int x0 = (sx - minX) * S, z0 = (sz - minZ) * S;
    const bool west = SegmentExists(source, sx - 1, sz), east = SegmentExists(source, sx + 1, sz);
    const bool south = SegmentExists(source, sx, sz - 1), north = SegmentExists(source, sx, sz + 1);
    const int vertices = data->VertexCount();
    auto height = [&](int x, int z) { return data->Heights[static_cast<size_t>(std::clamp(z, 0, side)) * vertices + std::clamp(x, 0, side)]; };
    auto isLand = [&](int x, int z) { return x >= 0 && z >= 0 && x < side && z < side && data->Holes[static_cast<size_t>(z) * side + x] == 0; };

    // Heights continue the neighbours' edges, blended by the distance to each. Vertices on an existing cell stay
    std::vector<float> heights(static_cast<size_t>(S + 1) * (S + 1));
    for (int z = 0; z <= S; z++)
    {
        for (int x = 0; x <= S; x++)
        {
            const int gx = x0 + x, gz = z0 + z;
            float sum = 0.0f, weight = 0.0f;
            auto add = [&](bool has, float value, float distance)
            {
                if (has)
                {
                    const float w = 1.0f / (1.0f + distance * distance);
                    sum += value * w;
                    weight += w;
                }
            };
            add(west, height(x0, gz), static_cast<float>(x));
            add(east, height(x0 + S, gz), static_cast<float>(S - x));
            add(south, height(gx, z0), static_cast<float>(z));
            add(north, height(gx, z0 + S), static_cast<float>(S - z));
            heights[static_cast<size_t>(z) * (S + 1) + x] = weight > 0.0f ? sum / weight : height(gx, gz);
        }
    }
    for (int z = 0; z <= S; z++)
    {
        for (int x = 0; x <= S; x++)
        {
            const int gx = x0 + x, gz = z0 + z;
            if (gx > side || gz > side)
            {
                continue;
            }
            const bool onLand = isLand(gx - 1, gz - 1) || isLand(gx, gz - 1) || isLand(gx - 1, gz) || isLand(gx, gz);
            if (!onLand)
            {
                data->Heights[static_cast<size_t>(gz) * vertices + gx] = heights[static_cast<size_t>(z) * (S + 1) + x];
            }
        }
    }
    // Paint from the nearest neighbour's edge cell, no grass, no holes
    for (int z = 0; z < S; z++)
    {
        for (int x = 0; x < S; x++)
        {
            const int gx = x0 + x, gz = z0 + z;
            if (gx >= side || gz >= side)
            {
                continue;
            }
            int fromX = -1, fromZ = -1, best = INT_MAX;
            auto consider = [&](bool has, int cx, int cz, int distance)
            {
                if (has && distance < best)
                {
                    best = distance;
                    fromX = cx;
                    fromZ = cz;
                }
            };
            consider(west, x0 - 1, gz, x);
            consider(east, x0 + S, gz, S - 1 - x);
            consider(south, gx, z0 - 1, z);
            consider(north, gx, z0 + S, S - 1 - z);
            const size_t to = static_cast<size_t>(gz) * side + gx;
            if (fromX >= 0 && fromX < side && fromZ >= 0 && fromZ < side)
            {
                const size_t from = static_cast<size_t>(fromZ) * side + fromX;
                data->Splat[0][to] = data->Splat[0][from];
                data->Splat[1][to] = data->Splat[1][from];
            }
            data->Grass[to] = 0;
            data->Holes[to] = 0;
        }
    }
    data->AllChanged();
    return data;
}

std::shared_ptr<TerrainData> TerrainTools::RemoveSegment(const TerrainData& source, int sx, int sz, int& shiftX, int& shiftZ)
{
    shiftX = shiftZ = 0;
    if (!SegmentExists(source, sx, sz) || CountSegments(source) <= 1)
    {
        return nullptr;
    }
    auto data = source.Clone();
    data->File = source.File;
    const int S = SegmentCells;
    const int x1 = std::min((sx + 1) * S, data->Resolution), z1 = std::min((sz + 1) * S, data->Resolution);
    for (int z = sz * S; z < z1; z++)
    {
        for (int x = sx * S; x < x1; x++)
        {
            const size_t i = static_cast<size_t>(z) * data->Resolution + x;
            data->Holes[i] = 255;
            data->Grass[i] = 0;
        }
    }
    for (auto& [model, poses] : data->Details)
    {
        poses.erase(std::remove_if(poses.begin(), poses.end(), [&](const Math::Matrix& pose)
        {
            const Math::Vector3 p = pose.GetPosition() / data->CellSize;
            return p.x >= sx * S && p.x < x1 && p.z >= sz * S && p.z < z1;
        }), poses.end());
    }

    // Crop the grid to the segments that are left
    const int segments = GetSegmentsPerSide(*data);
    int minX = INT_MAX, minZ = INT_MAX, maxX = -1, maxZ = -1;
    for (int z = 0; z < segments; z++)
    {
        for (int x = 0; x < segments; x++)
        {
            if (SegmentExists(*data, x, z))
            {
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minZ = std::min(minZ, z); maxZ = std::max(maxZ, z);
            }
        }
    }
    const int side = std::max(maxX - minX + 1, maxZ - minZ + 1) * S;
    if (side < data->Resolution || minX > 0 || minZ > 0)
    {
        shiftX = minX;
        shiftZ = minZ;
        auto cropped = Reframe(*data, minX * S, minZ * S, std::min(side, data->Resolution));
        cropped->AllChanged();
        return cropped;
    }
    data->AllChanged();
    return data;
}

void TerrainTools::UnpackWeights(uint32_t first, uint32_t second, float weights[TerrainData::MaxLayers])
{
    for (int i = 0; i < 4; i++)
    {
        weights[i] = ((first >> (i * 8)) & 0xFF) / 255.0f;
        weights[4 + i] = ((second >> (i * 8)) & 0xFF) / 255.0f;
    }
}

void TerrainTools::PackWeights(const float weights[TerrainData::MaxLayers], uint32_t& first, uint32_t& second)
{
    float total = 0.0f;
    for (int i = 0; i < TerrainData::MaxLayers; i++)
    {
        total += std::max(weights[i], 0.0f);
    }
    int bytes[TerrainData::MaxLayers];
    float remainders[TerrainData::MaxLayers];
    int sum = 0;
    for (int i = 0; i < TerrainData::MaxLayers; i++)
    {
        const float w = total > 0.0f ? std::max(weights[i], 0.0f) / total : (i == 0 ? 1.0f : 0.0f);
        const float scaled = std::clamp(w * 255.0f, 0.0f, 255.0f);
        bytes[i] = static_cast<int>(std::floor(scaled));
        remainders[i] = scaled - bytes[i];
        sum += bytes[i];
    }
    // The units lost to rounding down go to the layers with the largest remainders, so the weights add up to exactly
    // 255. Rounding each layer to nearest and fixing the sum on the heaviest one kept small layers at 1 forever (two
    // layers at half a unit both rounded up, and the painted layer lost the step it had just made)
    for (int left = 255 - sum; left > 0; left--)
    {
        int best = 0;
        for (int i = 1; i < TerrainData::MaxLayers; i++)
        {
            if (remainders[i] > remainders[best])
            {
                best = i;
            }
        }
        bytes[best]++;
        remainders[best] = -1.0f;
    }
    first = 0;
    second = 0;
    for (int i = 0; i < 4; i++)
    {
        first |= static_cast<uint32_t>(bytes[i]) << (i * 8);
        second |= static_cast<uint32_t>(bytes[4 + i]) << (i * 8);
    }
}

void TerrainTools::PaintLayer(float weights[TerrainData::MaxLayers], int layer, float target, float amount)
{
    if (layer < 0 || layer >= TerrainData::MaxLayers)
    {
        return;
    }
    amount = std::clamp(amount, 0.0f, 1.0f);
    const float current = weights[layer];
    // Called once per change with the full step (the terrain editor's brush mixes from the stroke's start weights):
    // called again and again with small amounts, steps under half a byte round back to the stored value
    const float next = std::clamp(current + (target - current) * amount, 0.0f, 1.0f);
    float others = 0.0f;
    for (int i = 0; i < TerrainData::MaxLayers; i++)
    {
        if (i != layer)
        {
            others += weights[i];
        }
    }
    const float remaining = 1.0f - next;
    if (others > 1e-5f)
    {
        const float scale = remaining / others;
        for (int i = 0; i < TerrainData::MaxLayers; i++)
        {
            if (i != layer)
            {
                weights[i] *= scale;
            }
        }
    }
    else if (remaining > 0.0f)
    {
        // Erasing the only layer: the rest goes to the first other layer
        weights[layer == 0 ? 1 : 0] = remaining;
    }
    weights[layer] = next;
}
