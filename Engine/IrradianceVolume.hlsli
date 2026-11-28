// Sampling the GI volume (IrradianceVolumeManager), shared by PBR_PS and IrradianceTrace_CS (bounces).
//
// The probes form a sparse grid: an octree of cells in each chunk, fine cells (the volume's spacing) near geometry,
// coarser ones (2, 4, 8, 16 x the spacing) further away. Neighbouring cells differ by one level at most. Probes sit on
// cell corners and are shared by every cell that has them as a corner.
//
// The including file declares, before including this:
//   Texture2D<float4> volumeIrradianceMap  per probe 7 texels in a row of 256 probes: 6 ambient cube directions, then
//                                          offset (xyz) and level + 1 (w, 0 = unused probe)
//   Texture2D<float2> volumeDistanceMap    16x16 tiles, 256 per row: mean distance and mean squared distance divided by
//                                          the probe's max distance (and its square)
//   StructuredBuffer<uint2> volumeChunks   per chunk: first entry, log2 of the entries per axis
//   StructuredBuffer<uint> volumeEntries   per entry (a cube of the chunk's finest cells): the cell that holds it
//   StructuredBuffer<uint4> volumeCells    3 per cell: the 8 corner probes, then (level, side block, -, -)
//   StructuredBuffer<uint> volumeSides     side blocks, one byte per voxel: the cell's corners on the voxel's side
// and the macros GI_ORIGIN (float4: first probe, spacing), GI_CHUNKS (float3: chunks per axis), GI_CHUNK_CELLS
// (finest cells per chunk edge), GI_SIDE_RESOLUTION (voxels per cell edge of a side block), GI_BOX_MIN, GI_BOX_MAX,
// GI_INTENSITY and GI_BAKED (bool)

#define GI_PROBES_PER_ROW 256
#define GI_IRRADIANCE_TEXELS 7
#define GI_DEPTH_TILE 16
#define GI_NO_SIDES 0xFFFFFFFF

int3 VolumeProbeTexel(uint probe, uint texel)
{
    return int3((probe % GI_PROBES_PER_ROW) * GI_IRRADIANCE_TEXELS + texel, probe / GI_PROBES_PER_ROW, 0);
}

// Light arriving at a surface with this normal, from a probe's ambient cube (six directions weighted by normal^2)
float3 VolumeProbeIrradiance(uint probe, float3 normal)
{
    const float3 squared = normal * normal;
    const uint3 sides = uint3(normal.x < 0.0 ? 1 : 0, normal.y < 0.0 ? 3 : 2, normal.z < 0.0 ? 5 : 4);
    return squared.x * volumeIrradianceMap.Load(VolumeProbeTexel(probe, sides.x)).rgb
         + squared.y * volumeIrradianceMap.Load(VolumeProbeTexel(probe, sides.y)).rgb
         + squared.z * volumeIrradianceMap.Load(VolumeProbeTexel(probe, sides.z)).rgb;
}

// The longest distance a probe's distance map holds: 1.5 times the diagonal of the largest cell it is a corner of,
// like DDGI. level = the offset texel's w - 1
float VolumeProbeMaxDistance(float level)
{
    return GI_ORIGIN.w * exp2(level) * 1.5 * 1.7320508;
}

// Mean distance and mean squared distance the probe saw in a direction, bilinear inside its 16x16 tile
float2 VolumeProbeDistance(uint probe, float3 direction, float maxDistance)
{
    const float2 tile = float2(probe % GI_PROBES_PER_ROW, probe / GI_PROBES_PER_ROW) * GI_DEPTH_TILE;
    const float2 texel = Encode(direction) * GI_DEPTH_TILE - 0.5;
    const float2 base = floor(texel);
    const float2 f = texel - base;
    const int2 a = int2(clamp(base, 0.0, GI_DEPTH_TILE - 1.0) + tile);
    const int2 b = int2(clamp(base + 1.0, 0.0, GI_DEPTH_TILE - 1.0) + tile);
    const float2 d00 = volumeDistanceMap.Load(int3(a.x, a.y, 0));
    const float2 d10 = volumeDistanceMap.Load(int3(b.x, a.y, 0));
    const float2 d01 = volumeDistanceMap.Load(int3(a.x, b.y, 0));
    const float2 d11 = volumeDistanceMap.Load(int3(b.x, b.y, 0));
    return lerp(lerp(d00, d10, f.x), lerp(d01, d11, f.x), f.y) * float2(maxDistance, maxDistance * maxDistance);
}

struct VolumeCell
{
    uint4 ProbesA;      // corners 0-3, corner i = (i & 1, (i >> 1) & 1, i >> 2)
    uint4 ProbesB;      // corners 4-7
    float3 Origin;      // lowest corner, in finest cells from GI_ORIGIN
    float Size;         // in finest cells
    uint SideBlock;
};

// The cell holding a point of the grid (in finest cells from GI_ORIGIN). grid is clamped into the volume's chunks
VolumeCell VolumeFindCell(inout float3 grid)
{
    const float chunkCells = GI_CHUNK_CELLS;
    const float3 chunkCounts = GI_CHUNKS;
    grid = clamp(grid, 0.0, chunkCounts * chunkCells - 0.0001);
    const float3 chunk = min(floor(grid / chunkCells), chunkCounts - 1.0);
    const uint2 chunkData = volumeChunks[(uint) (chunk.x + chunkCounts.x * (chunk.y + chunkCounts.y * chunk.z))];
    const float resolution = (float) (1u << chunkData.y);
    const float unit = chunkCells / resolution;
    const float3 entry = min(floor((grid - chunk * chunkCells) / unit), resolution - 1.0);
    const uint cellIndex = volumeEntries[chunkData.x + (uint) (entry.x + resolution * (entry.y + resolution * entry.z))];
    const uint4 info = volumeCells[cellIndex * 3 + 2];
    VolumeCell cell;
    cell.ProbesA = volumeCells[cellIndex * 3];
    cell.ProbesB = volumeCells[cellIndex * 3 + 1];
    cell.Size = (float) (1u << info.x);
    cell.Origin = chunk * chunkCells + floor(entry * unit / cell.Size) * cell.Size;
    cell.SideBlock = info.y;
    return cell;
}

// The corners of the cell on the point's side of the geometry (IrradianceVolumeManager::ComputeCellSides). A voxel
// whose center is in geometry is unknown, the one a voxel further along the normal (into the open) decides then
uint VolumeSideMask(float3 samplePosition, float3 normal, VolumeCell cell)
{
    uint mask = 0xFF;
    const float resolution = GI_SIDE_RESOLUTION;
    [branch]
    if (cell.SideBlock != GI_NO_SIDES && resolution > 0.5)
    {
        const uint size = (uint) resolution;
        const uint blockWords = size * size * size / 4;
        const float spacing = GI_ORIGIN.w;
        bool found = false;
        [unroll]
        for (uint step = 0; step < 3; step++)
        {
            const float3 voxelPosition = samplePosition + normal * (step * spacing * cell.Size / resolution);
            const float3 local = clamp(((voxelPosition - GI_ORIGIN.xyz) / spacing - cell.Origin) / cell.Size, 0.0, 0.9999);
            const uint3 v = (uint3) floor(local * resolution);
            const uint voxel = v.x + size * (v.y + size * v.z);
            const uint side = (volumeSides[cell.SideBlock * blockWords + voxel / 4] >> ((voxel % 4) * 8)) & 0xFF;
            if (!found && side != 0)
            {
                mask = side;
                found = true;
            }
        }
    }
    return mask;
}

// Blends the 8 probes of the cell around the point. Probes on the other side of geometry that splits the cell are
// dropped (side map), and so is a probe when the geometry it saw is closer than the point, the test from DDGI
// (Majercik et al. 2019, 2021). weight is how much of the result comes from the volume, fading out over a spacing
// outside its box. translucency adds that much of the light from behind (foliage, like the sky's irradiance)
float3 SampleIrradianceVolume(float3 position, float3 normal, float3 toCamera, float translucency, out float weight)
{
    // No early returns, they make the compiler warn about the loop
    weight = 0.0;
    float3 result = 0.0;
    const float spacing = GI_ORIGIN.w;
    // Faded by the box the user placed, not the grid. A box that matches a room put the room's floor, walls and
    // ceiling in the grid's outer cell, and the fade mixed the sky's light into all of them
    const float outsideDistance = length(max(max(GI_BOX_MIN - position, position - GI_BOX_MAX), 0.0));
    const float edge = -outsideDistance / spacing;
    const bool active = GI_BAKED && edge > -1.0;

    // Looking up from slightly above the surface and toward the camera keeps flat surfaces from shadowing themselves.
    // Surfaces are always in the finest cells, so the finest spacing is the scale
    const float3 samplePosition = position + (normal * 0.2 + toCamera * 0.8) * (0.3 * spacing);

    float totalWeight = 0.0;
    [branch]
    if (active)
    {
    float3 grid = (samplePosition - GI_ORIGIN.xyz) / spacing;
    const VolumeCell cell = VolumeFindCell(grid);
    const float3 alpha = saturate((grid - cell.Origin) / cell.Size);
    const uint sides = VolumeSideMask(samplePosition, normal, cell);
    [unroll]
    for (uint i = 0; i < 8; i++)
    {
        const float3 corner = float3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        const uint probe = i < 4 ? cell.ProbesA[i & 3] : cell.ProbesB[i & 3];
        const float4 offset = volumeIrradianceMap.Load(VolumeProbeTexel(probe, 6));
        // w = 0: the probe is inside geometry
        const float used = offset.w > 0.5 ? 1.0 : 0.0;
        const float3 probePosition = GI_ORIGIN.xyz + (cell.Origin + corner * cell.Size) * spacing + offset.xyz;

        // Trilinear weight, applied after the crushing below like DDGI does
        const float3 trilinear = max(lerp(1.0 - alpha, alpha, corner), 0.001);
        float probeWeight = 1.0;

        // Probes behind the surface hardly count. DDGI keeps 0.2 of their weight, which showed as light along the
        // edges of closed rooms where a probe outside passed the visibility test. A little stays so a point with
        // every probe behind it (thin geometry) still gets some light
        const float3 toProbe = normalize(probePosition - position);
        const float facing = (dot(toProbe, normal) + 1.0) * 0.5;
        probeWeight *= facing * facing + 0.02;

        // Visibility: if the point is further away than what the probe saw in its direction, it is likely hidden
        const float3 probeToPoint = samplePosition - probePosition;
        const float distance = length(probeToPoint);
        const float2 moments = VolumeProbeDistance(probe, probeToPoint / max(distance, 0.0001), VolumeProbeMaxDistance(max(offset.w, 1.0) - 1.0));
        float visibility = 1.0;
        if (distance > moments.x)
        {
            const float variance = abs(moments.y - moments.x * moments.x);
            const float difference = distance - moments.x;
            visibility = variance / (variance + difference * difference);
            visibility = max(visibility * visibility * visibility, 0.0);
        }
        probeWeight *= max(visibility, 0.05);

        // Very small weights are crushed further, they mostly come from probes that shouldn't count at all
        if (probeWeight < 0.2)
        {
            probeWeight *= probeWeight * probeWeight / 0.04;
        }

        probeWeight *= trilinear.x * trilinear.y * trilinear.z * used * ((sides >> i) & 1);

        // Blended in square root space and squared at the end (DDGI's perceptual blending). In linear space one bright
        // probe outside a dark room lit up everything it still had a small weight on
        float3 irradiance = VolumeProbeIrradiance(probe, normal);
        [branch]
        if (translucency > 0.0)
        {
            irradiance += VolumeProbeIrradiance(probe, -normal) * translucency;
        }
        result += sqrt(max(irradiance, 0.0)) * probeWeight;
        totalWeight += probeWeight;
    }
    }

    if (totalWeight > 0.000001)
    {
        result /= totalWeight;
        result *= result;
        weight = saturate(edge + 1.0);
    }
    return result * GI_INTENSITY;
}
