#include "Shader.h"
#include <string>

// "SpectralTerrain.hlsli": the terrain's vertex stage, its textures and constants, the standard layer blending
// (TerrainSurface) and the grass blades. The engine's own terrain and grass shaders are compiled from it at startup
// (TerrainRenderer), and project terrain shaders include it, so both use the same code. See Docs/Terrain.md.
// Several raw strings, each under MSVC's 16 KB string literal limit
const char* Shader::TerrainHeader()
{
    static const std::string header = std::string(R"HLSL(// SpectralTerrain.hlsli: built into the engine, see Docs/Terrain.md
#ifndef SPECTRAL_TERRAIN_HLSLI
#define SPECTRAL_TERRAIN_HLSLI
// WriteSurface (Spectral.hlsli) cuts the holes and draws the editor's brush on terrain pixels
#define SPECTRAL_TERRAIN
#include "Spectral.hlsli"

#define TERRAIN_MAX_LAYERS 8

// Terrain space: meters from the terrain's corner, y up. A cell is one quad of the height grid (TerrainCellSize meters),
// "cell" coordinates below are terrain space xz / TerrainCellSize (0..TerrainResolution)
Texture2D<float> TerrainHeightMap : register(t64);  // Height in meters per grid vertex, (Resolution + 1)^2
Texture2D<float2> TerrainNormalMap : register(t65); // x, z of the grid vertex's normal (terrain space)
Texture2D TerrainSplat0 : register(t66);            // Paint weights of layers 0-3, one texel per cell
Texture2D TerrainSplat1 : register(t67);            // Layers 4-7
Texture2D<float> TerrainHoleMap : register(t68);    // 1 = hole, one texel per cell
Texture2D TerrainGrassMap : register(t69);          // Painted grass density, a channel per grass type
Texture2D TerrainColorMap : register(t70);          // The terrain's optional color map, stretched over all of it
StructuredBuffer<float4> TerrainNodes : register(t71); // Engine: the patches of this draw (x, y = first cell, z = LOD)
Texture2D TerrainAlbedo[TERRAIN_MAX_LAYERS] : register(t72); // Layer materials' base color
Texture2D TerrainNormal[TERRAIN_MAX_LAYERS] : register(t80); // Normal maps
Texture2D TerrainMask[TERRAIN_MAX_LAYERS] : register(t88);   // Roughness, or metallic/roughness/AO when combined
Texture2D TerrainAO[TERRAIN_MAX_LAYERS] : register(t96);     // Ambient occlusion maps (not used with a combined texture)
SamplerState TerrainSampler : register(s5); // Anisotropic and wrapping, for the layer textures
SamplerState TerrainDetailSampler : register(s6); // Less anisotropic (2x): the layers' normal, mask and AO maps

#define TERRAIN_LAYER_ALBEDO 1
#define TERRAIN_LAYER_NORMAL 2
#define TERRAIN_LAYER_MASK 4
#define TERRAIN_LAYER_COMBINED 8
#define TERRAIN_LAYER_TRIPLANAR 16
#define TERRAIN_LAYER_AO 32

cbuffer SpectralTerrain : register(b3)
{
    row_major float4x4 TerrainToWorld; // Terrain space to world (the object's position and rotation)
    row_major float4x4 WorldToTerrain;
    float TerrainResolution;        // Cells per side
    float TerrainCellSize;          // Meters per cell
    float TerrainLayerCount;
    float TerrainPatchQuads;        // Engine: quads per side of this draw's patches
    float3 TerrainCameraPosition;   // The camera in terrain space
    float TerrainHeightBlend;       // How much height difference layers blend over (0.01 = sharp, 1 = soft)
    float4 TerrainMorph[16];        // Engine: per LOD x = morph start, y = morph end (meters), z = cells per quad
    float4 TerrainLayerParams[8];   // x = texture repeats per meter, y = height blend, z = normal strength, w = flags
    float4 TerrainLayerColor[8];    // rgb = tint, a = height offset for the blend
    float4 TerrainLayerSurface[8];  // x = roughness, y = metallic, z = triplanar from this steepness (0..1), w = AO strength
    float4 TerrainBrush;            // Editor brush: xyz = center (terrain space), w = radius (0 = no brush)
    float4 TerrainBrushParams;      // x = hardness, y = strength, z = 1 when it erases
    float4 TerrainBrushColor;       // rgb, a = how strongly it tints
    float4 TerrainDetail;           // x = macro variation, y = far start, z = far range (m), w = far texture scale
    float4 TerrainColorMapParams;   // x = strength, y = 1 with a color map, z = full strength from this distance (m)
    float4 TerrainFlags;            // x = has holes, y = debug view (1 layers, 2 slope, 3 LOD, 4 holes), z = editor grid
    float4 TerrainGrassTint[4];     // Per grass type: rgb = its color, a = how much the ground under it takes it on
    float4 TerrainGrassLayers[4];   // Per grass type: x = the paint layer it grows on (-1 none), y = density there, z = field variation
};

// Slow patches over a grass field, about 25 m across, from lush (deeper green) to yellowed. amount = Field Variation.
// The blades and the ground under them (which is all that is left of far fields) use the same patches
float3 SpectralGrassFieldTint(float2 terrainXZ, float amount)
{
    // Gradient noise stays close to its middle: stretched so the patches reach both ends of the range
    const float field = clamp((FractalNoise(terrainXZ * 0.04 + 11.7, 2) - 0.5) * 4.5, -1.0, 1.0) * amount;
    return field < 0.0 ? lerp(1.0, float3(0.62, 0.92, 0.55), -field) : lerp(1.0, float3(1.55, 1.2, 0.42), field);
}

// ---- Positions

// Terrain space position of the pixel (meters, y = height)
float3 TerrainPosition(PSInput input)
{
    return input.objectPos;
}

// Cell coordinate of a terrain space position
float2 TerrainCell(float3 terrainPosition)
{
    return terrainPosition.xz / TerrainCellSize;
}

// 0..1 over the whole terrain (x, z)
float2 TerrainUV(PSInput input)
{
    return input.objectPos.xz / (TerrainResolution * TerrainCellSize);
}

float3 TerrainDirectionToWorld(float3 direction)
{
    return normalize(mul(direction, (float3x3) TerrainToWorld));
}

float3 WorldDirectionToTerrain(float3 direction)
{
    return normalize(mul(direction, (float3x3) WorldToTerrain));
}

// ---- The height field

// Height in meters at a cell coordinate
float TerrainHeightAtCell(float2 cell)
{
    cell = clamp(cell, 0.0, TerrainResolution);
    const int last = (int) TerrainResolution - 1;
    const int2 i = min((int2) floor(cell), int2(last, last));
    const float2 f = cell - (float2) i;
    // On the drawn triangles: the quad's diagonal goes from (x + 1, z) to (x, z + 1), like the collision
    const float h10 = TerrainHeightMap.Load(int3(i + int2(1, 0), 0));
    const float h01 = TerrainHeightMap.Load(int3(i + int2(0, 1), 0));
    const bool lower = f.x + f.y <= 1.0;
    const float corner = TerrainHeightMap.Load(int3(i + (lower ? int2(0, 0) : int2(1, 1)), 0));
    return lower ? corner + (h10 - corner) * f.x + (h01 - corner) * f.y
                 : corner + (h01 - corner) * (1.0 - f.x) + (h10 - corner) * (1.0 - f.y);
}

// Smooth normal of the height field at a cell coordinate (terrain space)
float3 TerrainNormalAtCell(float2 cell)
{
    const float2 uv = (clamp(cell, 0.0, TerrainResolution) + 0.5) / (TerrainResolution + 1.0);
    const float2 xz = TerrainNormalMap.SampleLevel(ClampSampler, uv, 0);
    return normalize(float3(xz.x, sqrt(saturate(1.0 - dot(xz, xz))), xz.y));
}

// The height field's normal under the pixel (terrain space), smoother than input.objectNormal on far, coarse patches
float3 TerrainSurfaceNormal(PSInput input)
{
    return TerrainNormalAtCell(TerrainCell(input.objectPos));
}

// 0 = flat, 1 = vertical
float TerrainSteepness(float3 terrainNormal)
{
    return 1.0 - saturate(terrainNormal.y);
}

// Holes are cells, blended between cell centers so their outlines are round instead of stairs
bool TerrainIsHole(float2 cell)
{
    return TerrainHoleMap.SampleLevel(ClampSampler, cell / TerrainResolution, 0) > 0.5;
}

// ---- Paint

// Where the paint and grass maps are read for a cell coordinate. They hold one texel per cell, so a small hard brush
// showed as blocky squares (bilinear steps along the cell grid); reading them at a noise-moved position (about half a
// cell, at most 1.5) makes the outlines irregular. Every reader goes through it (layer blend, grass blades, the ground
// tint, TerrainData::PaintCell on the CPU for ground details), so layers and the grass on them keep the same outline.
// TerrainData::GrassTileBorder must cover the move
float2 TerrainPaintCell(float2 cell)
{
    const float2 p = cell * 0.55;
    return cell + (float2(GradientNoise(p), GradientNoise(p + float2(17.31, 5.83))) - 0.5) * 3.0;
}

// Paint weight of every layer at a cell coordinate (bilinear between cells, read at TerrainPaintCell), they add up to about 1
void TerrainLayerWeights(float2 cell, out float weights[TERRAIN_MAX_LAYERS])
{
    const float2 uv = TerrainPaintCell(cell) / TerrainResolution;
    const float4 a = TerrainSplat0.SampleLevel(ClampSampler, uv, 0);
    const float4 b = TerrainSplat1.SampleLevel(ClampSampler, uv, 0);
    weights[0] = a.x; weights[1] = a.y; weights[2] = a.z; weights[3] = a.w;
    weights[4] = b.x; weights[5] = b.y; weights[6] = b.z; weights[7] = b.w;
}

// Paint weight of one layer under the pixel
float TerrainLayerWeight(PSInput input, int layer)
{
    float weights[TERRAIN_MAX_LAYERS];
    TerrainLayerWeights(TerrainCell(input.objectPos), weights);
    float weight = 0.0;
    [unroll]
    for (int i = 0; i < TERRAIN_MAX_LAYERS; i++)
    {
        weight = i == layer ? weights[i] : weight;
    }
    return weight;
}

// Grass density of every grass type at a cell coordinate, painted or grown from its layer (weights from TerrainLayerWeights
// at the same cell)
float4 TerrainGrassDensities(float2 cell, float weights[TERRAIN_MAX_LAYERS])
{
    float4 density = TerrainGrassMap.SampleLevel(ClampSampler, TerrainPaintCell(cell) / TerrainResolution, 0);
    [unroll]
    for (int g = 0; g < 4; g++)
    {
        const int layer = (int) TerrainGrassLayers[g].x;
        if (layer >= 0 && layer < TERRAIN_MAX_LAYERS)
            density[g] = max(density[g], weights[layer] * TerrainGrassLayers[g].y);
    }
    return saturate(density);
}

// Painted grass density of one grass type (0..3) at a cell coordinate
float TerrainGrassDensity(float2 cell, int grassType)
{
    const float4 d = TerrainGrassMap.SampleLevel(ClampSampler, TerrainPaintCell(cell) / TerrainResolution, 0);
    return grassType == 0 ? d.x : grassType == 1 ? d.y : grassType == 2 ? d.z : d.w;
}
)HLSL")
    + R"HLSL(
// ---- Layers

// One layer's material at a point. Normal is in terrain space
struct TerrainLayer
{
    float3 Albedo; // sRGB like the textures
    float3 Normal;
    float Roughness;
    float Metallic;
    float AO;
    float Height;  // For height blending: the albedo's brightness + the layer's height offset
};

// Tangent space normal sample to terrain space for planar xz mapping (u = +x, v = -z)
float3 TerrainPlanarNormal(float3 tangentNormal, float3 surfaceNormal)
{
    const float3 tangent = normalize(float3(1, 0, 0) - surfaceNormal * surfaceNormal.x);
    const float3 binormal = cross(surfaceNormal, tangent);
    return normalize(tangentNormal.x * tangent + tangentNormal.y * binormal + tangentNormal.z * surfaceNormal);
}

// Samples a layer's textures at uv with explicit gradients (allowed inside branches). readAO = aoMap is the layer's AO map
TerrainLayer SpectralTerrainSampleLayerAt(Texture2D albedoMap, Texture2D normalMap, Texture2D maskMap, Texture2D aoMap, bool readAO, int layer, float2 uv, float2 dx, float2 dy)
{
    TerrainLayer l;
    const uint flags = (uint) TerrainLayerParams[layer].w;
    float3 albedo = (flags & TERRAIN_LAYER_ALBEDO) ? albedoMap.SampleGrad(TerrainSampler, uv, dx, dy).rgb : 1.0;
    l.Albedo = albedo * TerrainLayerColor[layer].rgb;
    l.Normal = float3(0, 0, 1);
    if (flags & TERRAIN_LAYER_NORMAL)
    {
        float3 n = UnpackNormal(normalMap.SampleGrad(TerrainDetailSampler, uv, dx, dy));
        n.xy *= TerrainLayerParams[layer].z;
        l.Normal = normalize(n);
    }
    l.Roughness = TerrainLayerSurface[layer].x;
    l.Metallic = TerrainLayerSurface[layer].y;
    l.AO = 1.0;
    if (flags & TERRAIN_LAYER_MASK)
    {
        const float4 mask = maskMap.SampleGrad(TerrainDetailSampler, uv, dx, dy);
        if (flags & TERRAIN_LAYER_COMBINED)
        {
            l.Metallic = mask.r;
            l.Roughness = mask.g;
            l.AO = lerp(1.0, mask.b, TerrainLayerSurface[layer].w);
        }
        else
        {
            l.Roughness = mask.r;
        }
    }
    // A separate AO map, like the standard material's. Without it crevices reflected the full sky
    if (readAO && (flags & TERRAIN_LAYER_AO) && !(flags & TERRAIN_LAYER_COMBINED))
    {
        l.AO = lerp(1.0, aoMap.SampleGrad(TerrainDetailSampler, uv, dx, dy).r, TerrainLayerSurface[layer].w);
    }
    l.Height = dot(albedo, float3(0.3, 0.59, 0.11)) + TerrainLayerColor[layer].a;
    return l;
}

// Only the base color, normal and blend height of a layer (the far texture scale blended over the near one: its
// roughness and AO stay the near scale's, at that distance both are low mips and the two reads cost a lot)
void SpectralTerrainSampleLayerColorAt(Texture2D albedoMap, Texture2D normalMap, int layer, float2 uv, float2 dx, float2 dy, out float3 albedoOut, out float3 normalOut, out float heightOut)
{
    const uint flags = (uint) TerrainLayerParams[layer].w;
    const float3 albedo = (flags & TERRAIN_LAYER_ALBEDO) ? albedoMap.SampleGrad(TerrainSampler, uv, dx, dy).rgb : 1.0;
    albedoOut = albedo * TerrainLayerColor[layer].rgb;
    normalOut = float3(0, 0, 1);
    if (flags & TERRAIN_LAYER_NORMAL)
    {
        float3 n = UnpackNormal(normalMap.SampleGrad(TerrainDetailSampler, uv, dx, dy));
        n.xy *= TerrainLayerParams[layer].z;
        normalOut = normalize(n);
    }
    heightOut = dot(albedo, float3(0.3, 0.59, 0.11)) + TerrainLayerColor[layer].a;
}

TerrainLayer TerrainSampleLayerAt(Texture2D albedoMap, Texture2D normalMap, Texture2D maskMap, Texture2D aoMap, int layer, float2 uv, float2 dx, float2 dy)
{
    return SpectralTerrainSampleLayerAt(albedoMap, normalMap, maskMap, aoMap, true, layer, uv, dx, dy);
}

// Without the AO map (kept for shaders written before it)
TerrainLayer TerrainSampleLayerAt(Texture2D albedoMap, Texture2D normalMap, Texture2D maskMap, int layer, float2 uv, float2 dx, float2 dy)
{
    return SpectralTerrainSampleLayerAt(albedoMap, normalMap, maskMap, maskMap, false, layer, uv, dx, dy);
}

TerrainLayer TerrainBlendLayers(TerrainLayer a, TerrainLayer b, float t)
{
    TerrainLayer l;
    l.Albedo = lerp(a.Albedo, b.Albedo, t);
    l.Normal = normalize(lerp(a.Normal, b.Normal, t));
    l.Roughness = lerp(a.Roughness, b.Roughness, t);
    l.Metallic = lerp(a.Metallic, b.Metallic, t);
    l.AO = lerp(a.AO, b.AO, t);
    l.Height = lerp(a.Height, b.Height, t);
    return l;
}

// A layer at a terrain space position. Planar from above (normal mapped around surfaceNormal), or triplanar where the
// layer asks for it and the ground is steep. far = 0..1 blend to a larger texture scale against visible tiling
TerrainLayer SpectralTerrainSampleLayer(Texture2D albedoMap, Texture2D normalMap, Texture2D maskMap, Texture2D aoMap, bool readAO, int layer, float3 position, float3 surfaceNormal, float far)
{
    const float repeats = TerrainLayerParams[layer].x;
    const float farScale = TerrainDetail.w;
    const uint flags = (uint) TerrainLayerParams[layer].w;
    const float steepness = TerrainSteepness(surfaceNormal);
    const float triplanarStart = TerrainLayerSurface[layer].z;
    const bool triplanar = (flags & TERRAIN_LAYER_TRIPLANAR) && steepness > triplanarStart;

    TerrainLayer result;
    const float2 uvTop = float2(position.x, -position.z) * repeats;
    const float2 dxTop = ddx(uvTop);
    const float2 dyTop = ddy(uvTop);
    [branch]
    if (!triplanar)
    {
        // Fully far: only the far scale is read
        const bool onlyFar = far > 0.999;
        const float scale = onlyFar ? farScale : 1.0;
        TerrainLayer nearLayer = SpectralTerrainSampleLayerAt(albedoMap, normalMap, maskMap, aoMap, readAO, layer, uvTop * scale, dxTop * scale, dyTop * scale);
        [branch]
        if (far > 0.001 && !onlyFar)
        {
            float3 farAlbedo, farNormal;
            float farHeight;
            SpectralTerrainSampleLayerColorAt(albedoMap, normalMap, layer, uvTop * farScale, dxTop * farScale, dyTop * farScale, farAlbedo, farNormal, farHeight);
            nearLayer.Albedo = lerp(nearLayer.Albedo, farAlbedo, far);
            nearLayer.Normal = normalize(lerp(nearLayer.Normal, farNormal, far));
            nearLayer.Height = lerp(nearLayer.Height, farHeight, far);
        }
        result = nearLayer;
        result.Normal = TerrainPlanarNormal(result.Normal, surfaceNormal);
    }
    else
    {
        // Three projections weighted by the normal, the top one fades in over the steepness range above the start
        float3 w = pow(abs(surfaceNormal), 4.0);
        w /= (w.x + w.y + w.z);
        const float2 uvX = float2(position.z, -position.y) * repeats;
        const float2 uvZ = float2(position.x, -position.y) * repeats;
        TerrainLayer x = SpectralTerrainSampleLayerAt(albedoMap, normalMap, maskMap, aoMap, readAO, layer, uvX, ddx(uvX), ddy(uvX));
        TerrainLayer y = SpectralTerrainSampleLayerAt(albedoMap, normalMap, maskMap, aoMap, readAO, layer, uvTop, dxTop, dyTop);
        TerrainLayer z = SpectralTerrainSampleLayerAt(albedoMap, normalMap, maskMap, aoMap, readAO, layer, uvZ, ddx(uvZ), ddy(uvZ));
        // Tangent space to terrain space per projection (whiteout style swizzles)
        const float3 nx = normalize(float3(x.Normal.z * sign(surfaceNormal.x), -x.Normal.y, x.Normal.x) + float3(surfaceNormal.x, 0, 0));
        const float3 ny = TerrainPlanarNormal(y.Normal, surfaceNormal);
        const float3 nz = normalize(float3(z.Normal.x, -z.Normal.y, z.Normal.z * sign(surfaceNormal.z)) + float3(0, 0, surfaceNormal.z));
        result.Albedo = x.Albedo * w.x + y.Albedo * w.y + z.Albedo * w.z;
        result.Normal = normalize(nx * w.x + ny * w.y + nz * w.z);
        result.Roughness = x.Roughness * w.x + y.Roughness * w.y + z.Roughness * w.z;
        result.Metallic = x.Metallic * w.x + y.Metallic * w.y + z.Metallic * w.z;
        result.AO = x.AO * w.x + y.AO * w.y + z.AO * w.z;
        result.Height = x.Height * w.x + y.Height * w.y + z.Height * w.z;
    }
    return result;
}

TerrainLayer TerrainSampleLayer(Texture2D albedoMap, Texture2D normalMap, Texture2D maskMap, Texture2D aoMap, int layer, float3 position, float3 surfaceNormal, float far)
{
    return SpectralTerrainSampleLayer(albedoMap, normalMap, maskMap, aoMap, true, layer, position, surfaceNormal, far);
}

// Without the AO map (kept for shaders written before it)
TerrainLayer TerrainSampleLayer(Texture2D albedoMap, Texture2D normalMap, Texture2D maskMap, int layer, float3 position, float3 surfaceNormal, float far)
{
    return SpectralTerrainSampleLayer(albedoMap, normalMap, maskMap, maskMap, false, layer, position, surfaceNormal, far);
}

// The standard terrain: every painted layer sampled where it has weight and blended by height (rocks poke through
// sand instead of fading into it), far tiling broken up with a larger texture scale and slow noise, the color map
// faded in with distance. Returns the surface in world space, ready for WriteSurface
Surface TerrainSurface(PSInput input)
{
    const float3 position = TerrainPosition(input);
    const float2 cell = TerrainCell(position);
    const float3 surfaceNormal = TerrainNormalAtCell(cell);
    const float viewDistance = distance(position, TerrainCameraPosition);
    const float far = saturate((viewDistance - TerrainDetail.y) / max(TerrainDetail.z, 0.001));

    float weights[TERRAIN_MAX_LAYERS];
    TerrainLayerWeights(cell, weights);
    const float depth = max(TerrainHeightBlend, 0.001);

    // A layer's blend value is its weight + height * height blend, its height is the albedo's brightness (0..1) + its
    // offset. The lowest value the best layer can have is known before any texture is read: a layer whose highest
    // possible value stays below it minus the blend depth ends with no weight below, its textures aren't read
    float bestLow = -1000.0;
    [unroll]
    for (int k = 0; k < TERRAIN_MAX_LAYERS; k++)
    {
        if (k < (int) TerrainLayerCount && weights[k] > 0.004)
        {
            const float y = TerrainLayerParams[k].y;
            const float offset = TerrainLayerColor[k].a;
            bestLow = max(bestLow, weights[k] + min(offset * y, (offset + 1.0) * y));
        }
    }

    TerrainLayer layers[TERRAIN_MAX_LAYERS];
    float blend[TERRAIN_MAX_LAYERS];
    float highest = -1000.0;
    [unroll]
    for (int i = 0; i < TERRAIN_MAX_LAYERS; i++)
    {
        layers[i] = (TerrainLayer) 0;
        blend[i] = -1000.0;
        const float y = TerrainLayerParams[i].y;
        const float offset = TerrainLayerColor[i].a;
        const float reach = weights[i] + max(offset * y, (offset + 1.0) * y);
        [branch]
        if (i < (int) TerrainLayerCount && weights[i] > 0.004 && reach > bestLow - depth)
        {
            layers[i] = TerrainSampleLayer(TerrainAlbedo[i], TerrainNormal[i], TerrainMask[i], TerrainAO[i], i, position, surfaceNormal, far);
            // Height blending: a layer's height lifts its weight, the highest point wins within TerrainHeightBlend
            blend[i] = weights[i] + layers[i].Height * TerrainLayerParams[i].y;
            highest = max(highest, blend[i]);
        }
    }

    float3 albedo = 0.0;
    float3 normal = 0.0;
    float roughness = 0.0;
    float metallic = 0.0;
    float ao = 0.0;
    float total = 0.0;
    [unroll]
    for (int j = 0; j < TERRAIN_MAX_LAYERS; j++)
    {
        const float w = max(blend[j] - (highest - depth), 0.0);
        albedo += layers[j].Albedo * w;
        normal += layers[j].Normal * w;
        roughness += layers[j].Roughness * w;
        metallic += layers[j].Metallic * w;
        ao += layers[j].AO * w;
        total += w;
    }

    Surface s;
    if (total > 0.0001)
    {
        albedo /= total;
        s.Normal = TerrainDirectionToWorld(normalize(normal));
        roughness /= total;
        metallic /= total;
        ao /= total;
    }
    else
    {
        // Nothing painted (or no layers): a neutral ground
        albedo = float3(0.42, 0.40, 0.36);
        s.Normal = TerrainDirectionToWorld(surfaceNormal);
        roughness = 0.9;
        metallic = 0.0;
        ao = 1.0;
    }

    // The ground under grass takes on its color: no bare patches between the blades, and far fields stay green where
    // the blades are no longer drawn. It is also shaded by the blades above it
    const float4 grass = TerrainGrassDensities(cell, weights);
    [unroll]
    for (int g = 0; g < 4; g++)
    {
        albedo = lerp(albedo, TerrainGrassTint[g].rgb * SpectralGrassFieldTint(position.xz, TerrainGrassLayers[g].z), grass[g] * TerrainGrassTint[g].a);
        ao *= 1.0 - grass[g] * TerrainGrassTint[g].a * 0.4;
    }

    // Slow brightness variation, hides the repeat of the layer textures from far away
    if (TerrainDetail.x > 0.0)
    {
        const float noise = FractalNoise(position.xz * 0.013, 3) * 0.7 + ValueNoise(position.xz * 0.11) * 0.3;
        albedo *= 1.0 + (noise - 0.5) * 2.0 * TerrainDetail.x;
    }
    if (TerrainColorMapParams.y > 0.5)
    {
        const float3 mapColor = TerrainColorMap.Sample(ClampSampler, TerrainUV(input)).rgb;
        const float t = TerrainColorMapParams.x * saturate(viewDistance / max(TerrainColorMapParams.z, 0.001));
        albedo = lerp(albedo, mapColor, t);
    }

    s.Albedo = saturate(albedo);
    s.Alpha = 1.0;
    s.Roughness = roughness;
    s.Metallic = metallic;
    s.AO = ao;
    s.Emission = 0.0;
    s.Reflection = 0.0;
    s.ReflectionAmount = -1.0;
    return s;
}
)HLSL"
    + R"HLSL(
// ---- Engine: holes, the editor's brush and debug views. Called by WriteSurface for terrain and grass pixels
static const float3 SpectralTerrainDebugColors[8] =
{
    float3(0.9, 0.2, 0.2), float3(0.2, 0.8, 0.2), float3(0.2, 0.4, 1.0), float3(1.0, 0.85, 0.2),
    float3(0.9, 0.3, 0.9), float3(0.2, 0.9, 0.9), float3(1.0, 0.55, 0.1), float3(0.95, 0.95, 0.95)
};

void SpectralTerrainClipAndOverlay(PSInput input, inout Surface s)
{
    // Terrain pixels have color.w = 1, grass 0
    const bool isTerrain = input.color.w > 0.5;
    const float3 position = input.objectPos;
    const float2 cell = position.xz / TerrainCellSize;
    const float brushDistance = TerrainBrush.w > 0.0 ? distance(position.xz, TerrainBrush.xz) / TerrainBrush.w : 2.0;
    const float ringWidth = max(fwidth(brushDistance), 0.002);

    if (isTerrain && TerrainFlags.x > 0.5 && TerrainIsHole(cell))
        discard;

    if (isTerrain && TerrainFlags.y > 0.5)
    {
        const int mode = (int) TerrainFlags.y;
        if (mode == 1)
        {
            float weights[TERRAIN_MAX_LAYERS];
            TerrainLayerWeights(cell, weights);
            float3 color = 0.0;
            [unroll]
            for (int i = 0; i < TERRAIN_MAX_LAYERS; i++)
                color += SpectralTerrainDebugColors[i] * weights[i];
            s.Albedo = color;
        }
        else if (mode == 2)
        {
            const float steepness = TerrainSteepness(TerrainNormalAtCell(cell));
            const float degrees = acos(saturate(1.0 - steepness)) * 57.2958;
            s.Albedo = degrees < 20.0 ? lerp(float3(0.1, 0.7, 0.2), float3(0.9, 0.9, 0.2), degrees / 20.0)
                                      : lerp(float3(0.9, 0.9, 0.2), float3(0.9, 0.1, 0.1), saturate((degrees - 20.0) / 30.0));
        }
        else if (mode == 3)
        {
            s.Albedo = lerp(SpectralTerrainDebugColors[(uint) input.color.x % 8], 1.0, input.color.y * 0.6);
        }
    }

    // Editor grid lines every 10 m (and 1 m close up)
    if (isTerrain && TerrainFlags.z > 0.5)
    {
        const float2 meters = position.xz;
        const float2 coarse = abs(frac(meters / 10.0 + 0.5) - 0.5) / max(fwidth(meters / 10.0), 1e-5);
        const float2 fine = abs(frac(meters + 0.5) - 0.5) / max(fwidth(meters), 1e-5);
        const float lineCoarse = 1.0 - saturate(min(coarse.x, coarse.y));
        const float lineFine = (1.0 - saturate(min(fine.x, fine.y))) * saturate(1.0 - distance(position, TerrainCameraPosition) / 40.0);
        s.Albedo = lerp(s.Albedo, float3(1, 1, 1), max(lineCoarse * 0.5, lineFine * 0.25));
    }

    if (brushDistance < 1.0 + ringWidth * 2.0)
    {
        // Falloff shading inside, a crisp ring at the edge and at the hard core, a dot in the center
        const float hardness = TerrainBrushParams.x;
        const float inner = saturate((1.0 - brushDistance) / max(1.0 - hardness, 0.001));
        const float falloff = inner * inner * (3.0 - 2.0 * inner);
        const float ring = 1.0 - saturate(abs(brushDistance - 1.0) / (ringWidth * 1.5));
        const float core = hardness > 0.02 && hardness < 0.98 ? (1.0 - saturate(abs(brushDistance - hardness) / (ringWidth * 1.2))) * 0.5 : 0.0;
        const float center = 1.0 - saturate(brushDistance / (ringWidth * 3.0));
        const float3 color = TerrainBrushColor.rgb;
        s.Albedo = lerp(s.Albedo, color, saturate(falloff * TerrainBrushParams.y * TerrainBrushColor.a * 0.6));
        s.Albedo = lerp(s.Albedo, color, saturate(max(max(ring, core), center)));
    }
}

// ---- Engine: the terrain's vertex stage. Patches of TerrainPatchQuads^2 quads, LODs morph into the next coarser
// grid with distance (CDLOD), so neighbours of different LOD meet without cracks
PSInput SpectralTerrainVSMain(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
    const float4 node = TerrainNodes[instanceID];
    // Vertex ids are z * 33 + x for full (32 quad) and quarter (16 quad) patches alike
    const float2 grid = float2(vertexID % 33u, vertexID / 33u);
    const uint lod = (uint) node.z;
    const float step = TerrainMorph[lod].z;

    float2 cell = min(node.xy + grid * step, TerrainResolution);
    const float3 unmorphed = float3(cell.x * TerrainCellSize, TerrainHeightAtCell(cell), cell.y * TerrainCellSize);
    const float morph = saturate((distance(unmorphed, TerrainCameraPosition) - TerrainMorph[lod].x) / max(TerrainMorph[lod].y - TerrainMorph[lod].x, 0.001));
    // Odd grid vertices slide onto their even neighbour: at morph 1 the patch is the next LOD's grid
    cell = min(node.xy + (grid - fmod(grid, 2.0) * morph) * step, TerrainResolution);

    const float3 position = float3(cell.x * TerrainCellSize, TerrainHeightAtCell(cell), cell.y * TerrainCellSize);
    const float3 normal = TerrainNormalAtCell(cell);

    PSInput output;
    output.worldPos = mul(float4(position, 1.0), TerrainToWorld).xyz;
    output.position = WorldToClip(output.worldPos);
    output.normal = TerrainDirectionToWorld(normal);
    output.tangent = TerrainDirectionToWorld(normalize(float3(1, 0, 0) - normal * normal.x));
    output.binormal = normalize(cross(output.normal, output.tangent));
    output.texcoord = cell / TerrainResolution;
    output.color = half4(lod, morph, 0, 1); // x = LOD, y = morph, w = 1 marks terrain pixels
    output.objectPos = position;
    output.objectNormal = normal;
    output.objectOrigin = TerrainToWorld[3].xyz;
    output.objectScale = 1.0;
    return output;
}

// ---- Engine: shadows only need the holes cut
void SpectralTerrainShadowPSMain(PSInput input)
{
    if (TerrainIsHole(TerrainCell(input.objectPos)))
        discard;
}
)HLSL"
    + R"HLSL(
// ---- Grass: blades are made in the vertex shader from the density map. One instance is one blade, a triangle strip
cbuffer SpectralGrass : register(b4)
{
    float4 GrassBaseColor;      // At the root
    float4 GrassTipColor;
    float4 GrassDryColor;       // rgb, a = how much of the field is dry patches
    float4 GrassChannelMask;    // Which density channel (grass type) this draw reads
    float4 GrassLayerMask0;     // Paint layers that grow this grass by themselves (layers 0-3)
    float4 GrassLayerMask1;     // Layers 4-7
    float GrassHeightMin;       // Meters
    float GrassHeightMax;
    float GrassWidth;           // Meters at the root
    float GrassBladesPerTile;   // Blades of a full density tile up close
    float GrassTileSize;        // Meters
    float GrassBend;            // How far the blades lean over, 0..1
    float GrassWindStrength;
    float GrassWindSpeed;
    float2 GrassWindDirection;  // Terrain space xz
    float GrassRoughness;
    float GrassNormalBlend;     // 0 = blade normals, 1 = the ground's normal (softer, less noisy)
    float GrassMaxDistance;
    float GrassSegments;        // Strip segments per blade
    float GrassVariation;       // Random brightness and hue per blade
    float GrassInteractorCount;
    float4 GrassInteractors[4]; // Pushers (characters): xyz terrain space, w = radius
    float4 GrassShape;          // x = share of blades in clumps, y = clump size (m), z = tiles of this draw, w = its first tile
    float4 GrassLook;           // x = translucency, y = field color variation, z = shadow pass: smallest blade width (m), 0 = camera pass, w = distant thickness (px * 2 tan(fov / 2))
    float4 GrassBlade;          // x = roundness (1 = edges tilted 70 degrees), y = built-in blade detail, z = 1 with a blade texture, w = face camera
};
struct SpectralGrassTile
{
    float4 Placement; // x, y = tile corner (terrain space), z = blades (fractional: the last ones fade), w = first instance
    float4 Density;   // x = the highest density in the tile (the tile's blades are spread over it), y = distance,
                      // z = morph towards the next segment level (0..1), w = that level's segments
};
StructuredBuffer<SpectralGrassTile> GrassTiles : register(t71);
Texture2D GrassBladeTexture : register(t104); // Optional, u across the blade, v from the tip (0) to the root (1)

float3 SpectralBezier(float3 a, float3 b, float3 c, float t)
{
    return lerp(lerp(a, b, t), lerp(b, c, t), t);
}

// One vertex of a blade at t (0 = root, 1 = tip) on side sideSign (-1, +1, 0 at the tip): the curve, the taper and the
// turn towards the camera. tangent = the blade's direction there.
// Blades seen edge-on turn towards the camera (Ghost of Tsushima's view space thickening): side-on a flat strip is a
// line that vanishes. What shows as width on screen is the part of the offset across both the blade's direction at this
// vertex and the line of sight to it; shown is that part of the blade's side (+-1 facing the camera, 0 edge-on), and the
// push makes it at least GrassBlade.w. Measured per vertex: a curved blade's direction changes along it, and one axis for
// the whole blade (root to tip) left blades seen from above nearly invisible. The blade's middle decides which way every
// vertex is pushed, so the push keeps one way along the blade. Only the vertices move, the normal stays the blade's own:
// turning the normal too made blades change brightness as the camera moved. Checked on the CPU over 20000 blade shapes
// and views: at Face Camera 1 the thinnest blade keeps 60% of its width (16% of them were under a quarter without it)
float3 SpectralGrassBladePoint(float3 root, float3 control, float3 tip, float t, float rootWidth, float3 side, float sideSign,
    bool faceCamera, out float3 tangent)
{
    const float3 center = SpectralBezier(root, control, tip, t);
    tangent = normalize(lerp(control - root, tip - control, t) + 1e-5);
    const float width = rootWidth * (1.0 - pow(t, 1.4));
    float3 bladeSide = side;
    if (faceCamera)
    {
        const float3 middle = SpectralBezier(root, control, tip, 0.5);
        const float3 reference = cross(normalize(tip - root + 1e-5), normalize(TerrainCameraPosition - middle + 1e-4));
        const float3 across = cross(tangent, normalize(TerrainCameraPosition - center + 1e-4));
        const float acrossLength = length(across);
        if (acrossLength > 1e-4 && dot(reference, reference) > 1e-8)
        {
            float3 screenAcross = across / acrossLength;
            if (dot(screenAcross, reference) < 0.0)
                screenAcross = -screenAcross;
            const float showSign = dot(side, reference) < 0.0 ? -1.0 : 1.0;
            const float shown = dot(side, screenAcross);
            const float target = showSign * max(GrassBlade.w, showSign * shown);
            bladeSide = side + screenAcross * (target - shown);
        }
    }
    return center + bladeSide * width * 0.5 * sideSign;
}

// The ground's color at a cell, roughly as the terrain draws it (layer textures at a coarse mip, the grass tint):
// blade roots fade into it so the grass sits in the ground
float3 SpectralGrassGroundColor(float2 cell, float2 xz)
{
    float weights[TERRAIN_MAX_LAYERS];
    TerrainLayerWeights(cell, weights);
    float3 albedo = 0.0;
    float total = 0.0;
    [unroll]
    for (int i = 0; i < TERRAIN_MAX_LAYERS; i++)
    {
        [branch]
        if (i < (int) TerrainLayerCount && weights[i] > 0.004)
        {
            const uint flags = (uint) TerrainLayerParams[i].w;
            const float2 uv = float2(xz.x, -xz.y) * TerrainLayerParams[i].x;
            const float3 texel = (flags & TERRAIN_LAYER_ALBEDO) ? TerrainAlbedo[i].SampleLevel(TerrainSampler, uv, 6.0).rgb : 1.0;
            albedo += texel * TerrainLayerColor[i].rgb * weights[i];
            total += weights[i];
        }
    }
    albedo = total > 0.0001 ? albedo / total : float3(0.42, 0.40, 0.36);
    const float4 grass = TerrainGrassDensities(cell, weights);
    [unroll]
    for (int g = 0; g < 4; g++)
        albedo = lerp(albedo, TerrainGrassTint[g].rgb * SpectralGrassFieldTint(xz, TerrainGrassLayers[g].z), grass[g] * TerrainGrassTint[g].a);
    return albedo;
}
)HLSL"
    + R"HLSL(
PSInput SpectralGrassVSMain(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
    PSInput output = (PSInput) 0;
    // Outside the clip volume: the blade is not drawn
    output.position = float4(2.0, 2.0, 2.0, 1.0);
    const bool shadowPass = GrassLook.z > 0.0;

    // Only this draw's tiles: the buffer holds one range per segment level (distant blades get fewer segments), and it
    // is usually larger than what was written, the rest is stale. Placement.w counts the instances from the range's start
    const uint tileCount = max((uint) GrassShape.z, 1u);
    uint low = (uint) GrassShape.w;
    uint high = low + tileCount - 1;
    [loop]
    while (low < high)
    {
        const uint middle = (low + high + 1) / 2;
        if (GrassTiles[middle].Placement.w <= (float) instanceID)
            low = middle;
        else
            high = middle - 1;
    }
    const float4 tile = GrassTiles[low].Placement;
    const float2 tileMorph = GrassTiles[low].Density.zw;
    const float tileDensity = max(GrassTiles[low].Density.x, 0.001);
    const float blade = (float) instanceID - tile.w;

    const float2 seed = tile.xy * 0.37 + float2(blade * 0.6180339, blade * 0.4142136);
    const float2 random = Hash22(seed + 13.17);
    float2 xz = tile.xy + random * GrassTileSize;
    // Clumps: most blades gather in tufts and fan out of them, the rest are scattered between. A blade joins the
    // nearest tuft center (one jittered center per clump cell, Voronoi) and is pulled towards it, which empties the
    // cell borders. Spreading blades evenly over a disc in every cell made an even carpet instead of tufts.
    // Each tuft has its own tightness, height and brightness, and is taller in the middle
    float2 clumpLean = 0.0;     // Outward, 0 at the center .. 1 at the tuft's edge
    float clumpHeight = 1.0;
    float clumpTint = 1.0;
    const float clumpSize = max(GrassShape.y, 0.05);
    const float3 clumpRandom = Hash33(float3(seed, 3.7));
    if (clumpRandom.x < GrassShape.x)
    {
        const float2 baseCell = floor(xz / clumpSize);
        float best = 1e9;
        float2 center = xz;
        float2 centerCell = baseCell;
        [unroll]
        for (int cz = -1; cz <= 1; cz++)
        {
            [unroll]
            for (int cx = -1; cx <= 1; cx++)
            {
                const float2 c = baseCell + float2(cx, cz);
                const float2 p = (c + 0.15 + Hash22(c + 0.5) * 0.7) * clumpSize;
                const float d = dot(p - xz, p - xz);
                if (d < best)
                {
                    best = d;
                    center = p;
                    centerCell = c;
                }
            }
        }
        const float3 tuft = Hash33(float3(centerCell, 8.1));
        const float pull = lerp(0.3, 0.6, tuft.x); // How tight the tuft is
        const float2 offset = (xz - center) * pull;
        xz = center + offset;
        const float edge = saturate(length(offset) / max(clumpSize * 0.6 * pull, 0.001));
        clumpLean = normalize(offset + 1e-5) * edge;
        clumpHeight = lerp(0.7, 1.25, tuft.y) * lerp(1.0, 0.65, edge * edge);
        clumpTint = 1.0 + (tuft.z - 0.5) * 0.25;
    }
    const float2 cell = xz / TerrainCellSize;
    if (any(cell < 0.0) || any(cell > TerrainResolution))
        return output;

    const float2 uv = TerrainPaintCell(cell) / TerrainResolution; // Where the layer blend reads the paint, so blades follow its outline
    float density = dot(TerrainGrassMap.SampleLevel(ClampSampler, uv, 0), GrassChannelMask);
    density = max(density, dot(TerrainSplat0.SampleLevel(ClampSampler, uv, 0), GrassLayerMask0) + dot(TerrainSplat1.SampleLevel(ClampSampler, uv, 0), GrassLayerMask1));
    const float3 random2 = Hash33(float3(seed, blade * 0.013) + 71.3);
    if (random2.x * tileDensity >= density || (TerrainFlags.x > 0.5 && TerrainIsHole(cell)))
        return output;
    const float3 root = float3(xz.x, TerrainHeightAtCell(cell), xz.y);
    const float viewDistance = distance(root, TerrainCameraPosition);
    // Thinning with distance per blade: how many of the tile's blades are kept at this blade's own distance, with the
    // curve BuildGrassTiles uses for the tile's count (which is only the most any of its blades needs, at its nearest
    // point). Decided per tile, neighbouring tiles had different blade counts and widths, and with Distant Thickness
    // (which sets the width per blade) the tiles showed as blocks that changed as the camera moved. The last third of
    // the kept blades fade in and out (appear below)
    const float bladeLod = min(1.0, pow(10.0 / max(viewDistance, 10.0), 1.35));
    const float kept = min(max(GrassBladesPerTile * tileDensity * bladeLod, 1.0), tile.z);
    const float fade = saturate((kept - blade) / max(kept * 0.3, 1.0));
    if (fade <= 0.0)
        return output;

    const float3 groundNormal = TerrainNormalAtCell(cell);
    const float distanceFade = saturate((GrassMaxDistance - viewDistance) / (GrassMaxDistance * 0.15));
    // Blades thinned out with distance or near the end of the grass distance fade in by width and color, at full
    // height: shrunk by height, they grew out of the ground as the camera moved
    const float appear = fade * distanceFade;
    if (appear <= 0.0)
        return output;
    const float height = lerp(GrassHeightMin, GrassHeightMax, random2.y) * lerp(0.55, 1.0, saturate(density * 1.5)) * clumpHeight;
    if (height <= 0.001)
        return output;
    // Fewer blades far away, each one wider so the field keeps its coverage (per blade, like the thinning). Only the
    // distance thinning counts: kept also scales with the tile's highest density, and widening by that made thin grass
    // (a layer painted over to a few percent) into fat sparse blades in 8 cell squares next to normal tiles
    const float widthScale = clamp(sqrt(GrassBladesPerTile * tileDensity / kept), 1.0, 4.0);

    const float yaw = random2.z * TAU;
    // The blade's flat side faces this way and leans this way. Blades in a tuft turn partly outwards, so they fan out
    const float2 facing = normalize(float2(cos(yaw), sin(yaw)) + clumpLean * 1.2 + 1e-5);
    const float3 side = float3(-facing.y, 0.0, facing.x);
    // Wind: slow gusts rolling over the field, smaller faster ripples inside them, and a quick flutter per blade
    const float2 windOffset = GrassWindDirection * Time * GrassWindSpeed;
    const float gust = GradientNoise(xz * 0.035 - windOffset * 0.35);
    const float ripple = GradientNoise(xz * 0.21 + 17.3 - windOffset * 1.3) - 0.5;
    // Per blade looks and flutter phase get their own random values: random places the blade in its tile, so
    // using it here made gradients across every tile with steps at the tile edges
    const float3 bladeRandom = Hash33(float3(seed, 9.7) + 41.9);
    const float flutter = sin(Time * GrassWindSpeed * 2.7 + bladeRandom.x * TAU) * 0.1;
    // Tufts fan out even with little Bend: scaled by Bend alone, they barely opened at the default 0.25
    float2 lean = facing * GrassBend * 0.6 + clumpLean * (0.3 + GrassBend)
        + GrassWindDirection * GrassWindStrength * (gust * 1.2 - 0.2 + ripple * 0.5 + flutter)
        + float2(-GrassWindDirection.y, GrassWindDirection.x) * GrassWindStrength * ripple * 0.35; // Some sway across the wind
    [loop]
    for (int i = 0; i < (int) GrassInteractorCount; i++)
    {
        const float3 pusher = GrassInteractors[i].xyz;
        const float2 away = xz - pusher.xz;
        const float reach = GrassInteractors[i].w;
        const float d = length(away);
        if (d < reach && abs(root.y - pusher.y) < reach + height)
            lean += (away / max(d, 0.001)) * (1.0 - d / reach) * 1.6;
    }
    const float leanLength = length(lean);
    if (leanLength > 1.4)
        lean *= 1.4 / leanLength;

    // A curved blade: stiff at the root, bending over higher up. The tip stays about one blade length from the root,
    // and the middle follows part of the lean so strong wind bends the blade lower down too
    const float3 tip = root + normalize(float3(lean.x, 1.0, lean.y)) * height;
    const float3 control = root + float3(lean.x * 0.18, 0.65, lean.y * 0.18) * height;

    const uint segments = (uint) GrassSegments;
    const uint level = min(vertexID / 2, segments);
    const float t = (float) level / (float) segments;
    const float sideSign = vertexID == segments * 2 ? 0.0 : ((vertexID & 1) ? 1.0 : -1.0);
    float rootWidth = GrassWidth * widthScale;
    // Shadow maps: at least about a texel wide, thinner blades break up into flickering speckles
    if (shadowPass)
        rootWidth = max(rootWidth, GrassLook.z * 0.9);
    // Distant Thickness: far blades keep about that many pixels of width, thinner ones flicker. Added in quadrature,
    // so close blades (much wider than that) keep their width and nothing jumps where it starts
    else if (GrassLook.w > 0.0)
    {
        const float smallest = GrassLook.w * viewDistance / max(ScreenSize().y, 1.0);
        rootWidth = sqrt(rootWidth * rootWidth + smallest * smallest);
    }
    rootWidth *= appear;
    // The shadow pass looks from the light, turning towards the camera means nothing there
    const bool faceCamera = !shadowPass && GrassBlade.w > 0.0;
    float3 tangent;
    float3 position = SpectralGrassBladePoint(root, control, tip, t, rootWidth, side, sideSign, faceCamera, tangent);
    // Geomorph: tiles switch to fewer segments at fixed distances (GroupGrassTiles). Before a switch the blades bend into
    // the next level's shape (each vertex onto the coarse strip between that level's two vertices around it), so the
    // switch itself changes nothing. Wide distant blades (Distant Thickness) showed whole tiles straightening at once
    [branch]
    if (tileMorph.x > 0.0)
    {
        const float coarse = max(tileMorph.y, 1.0);
        const float coarseT = t * coarse;
        const float j = min(floor(coarseT), coarse - 1.0);
        const float f = coarseT - j;
        float3 tangent0, tangent1;
        const float3 point0 = SpectralGrassBladePoint(root, control, tip, j / coarse, rootWidth, side, sideSign, faceCamera, tangent0);
        const float3 point1 = SpectralGrassBladePoint(root, control, tip, (j + 1.0) / coarse, rootWidth, side, sideSign, faceCamera, tangent1);
        position = lerp(position, lerp(point0, point1, f), tileMorph.x);
        tangent = normalize(lerp(tangent, normalize(lerp(tangent0, tangent1, f)), tileMorph.x));
    }

    output.worldPos = mul(float4(position, 1.0), TerrainToWorld).xyz;
    output.position = WorldToClip(output.worldPos);
    if (shadowPass)
        return output;

    // The flat blade's normal, blended towards the ground's for soft fields. The rounding across the blade is added per
    // pixel (SpectralGrassPSMain) after the normal is turned to the visible face: added here, the back faces of the
    // blades were flipped with it and rounded inwards
    const float softness = saturate(GrassNormalBlend + viewDistance / max(GrassMaxDistance, 1.0) * 0.5);
    float3 normal = normalize(cross(side, tangent));
    normal = normalize(lerp(normal, groundNormal, softness));
    // Roundness 1 tilts the edges 70 degrees outwards, soft normals take at most half of that away
    const float roundAngle = min(GrassBlade.x * 1.22, 1.4) * (1.0 - softness * 0.5);
    const float3 rounding = side * sideSign * tan(roundAngle);

    // Per blade: brightness and a slight hue shift
    const float variation = 1.0 + (bladeRandom.y - 0.5) * 2.0 * GrassVariation;
    const float hue = (bladeRandom.z - 0.5) * GrassVariation;
    // Over the field: slow patches from lush (deeper green) to yellowed, tens of meters across
    const float3 fieldTint = SpectralGrassFieldTint(xz, GrassLook.y);
    float3 color = lerp(GrassBaseColor.rgb, GrassTipColor.rgb, t) * fieldTint * variation * clumpTint * float3(1.0 + hue, 1.0, 1.0 - hue);
    const float dry = smoothstep(0.55, 0.8, ValueNoise(xz * 0.045 + 3.1)) * GrassDryColor.a;
    color = lerp(color, GrassDryColor.rgb * variation, dry * lerp(0.4, 1.0, t));
    // Blades bent over by a gust show more of their lit side: brighter waves roll across the field
    color *= 1.0 + saturate(gust - 0.5) * GrassWindStrength * t * 1.2;
    // The roots fade into the ground's color
    [branch]
    if (t < 0.4)
    {
        const float rootBlend = 1.0 - t / 0.4;
        color = lerp(color, SpectralGrassGroundColor(cell, xz), rootBlend * rootBlend * 0.5);
    }
    // A blade fading in starts in the ground's color, so the thin line it is at first doesn't stand out
    [branch]
    if (appear < 1.0)
        color = lerp(SpectralGrassGroundColor(cell, xz), color, appear);
    // Dense grass is dark down at the roots, light gets in from above
    const float rootAO = lerp(0.6, 0.2, saturate(density));

    output.normal = TerrainDirectionToWorld(normal);
    // Grass: added to the normal, outwards at the blade's edges. Only rotated: TerrainDirectionToWorld normalizes, which
    // made the length (the Roundness slider) always 1 and the zero at the tip a NaN
    output.tangent = mul(rounding, (float3x3) TerrainToWorld);
    output.binormal = TerrainDirectionToWorld(side);
    output.texcoord = float2(lerp(rootAO, 1.0, pow(t, 0.7)), t); // x = AO, y = height along the blade
    output.color = half4(color, 0); // w = 0 marks grass pixels
    output.objectPos = root;        // The same for the whole blade: the brush overlay uses the root
    output.objectNormal = float3(sideSign, bladeRandom.x, 0.0); // Grass: x = across the blade (-1..1), y = per blade random
    output.objectOrigin = TerrainToWorld[3].xyz;
    output.objectScale = 1.0;
    return output;
}

// Lighter midrib, darker edges and fine veins along the blade: rgb multiplies the color, a the light passing through
// (the thick midrib and veins let less through, the thin edges more, like Crysis' leaf thickness maps). Faded out where
// the blade is only a pixel or two wide, it would only shimmer there
float4 SpectralGrassBladeDetail(float across, float t, float bladeRandom, float strength)
{
    strength *= saturate(1.5 - fwidth(across) * 1.5);
    const float a = abs(across);
    const float midrib = 1.0 - smoothstep(0.0, 0.18, a);
    // A darker crease either side of the midrib, where the blade folds
    const float crease = smoothstep(0.12, 0.25, a) * (1.0 - smoothstep(0.25, 0.42, a));
    // Fine parallel veins along the blade, broken up a little along it
    const float veinLines = abs(frac(across * 4.0 + bladeRandom * 3.1) - 0.5) * 2.0;
    const float vein = (1.0 - smoothstep(0.0, 0.35, veinLines)) * lerp(0.6, 1.0, ValueNoise(float2(across * 3.0 + bladeRandom * 37.0, t * 6.0)));
    float shade = 1.0;
    shade += midrib * 0.4;
    shade -= crease * 0.25;
    shade -= smoothstep(0.5, 1.0, a) * 0.45;            // Edges curl away from the light
    shade -= vein * 0.18;
    // Blotches along the blade, and tips that dry out
    shade *= lerp(0.8, 1.15, ValueNoise(float2(bladeRandom * 53.0, t * 4.0)));
    const float3 tip = lerp(1.0, float3(1.25, 1.1, 0.65), smoothstep(0.7, 1.0, t));
    const float thickness = 1.0 - midrib * 0.6 - vein * 0.3 + smoothstep(0.55, 1.0, a) * 0.35;
    return lerp(1.0, float4(shade * tip, thickness), strength);
}

SurfaceOutput SpectralGrassPSMain(PSInput input, bool frontFace : SV_IsFrontFace) : SV_Target
{
    const float across = input.objectNormal.x;
    const float t = input.texcoord.y;
    Surface s;
    s.Albedo = input.color.rgb;
    float translucency = GrassLook.x;
    if (GrassBlade.z > 0.5)
    {
        // The texture's pattern around the blade's own colors: its average color (the last mip) counts as unchanged.
        // Alpha is how much light passes through (white = all of Translucency, veins painted darker stay dark when
        // backlit); textures without alpha read as 1
        const float2 uv = float2(across * 0.5 + 0.5, 1.0 - t);
        const float4 texel = GrassBladeTexture.Sample(TerrainSampler, uv);
        const float3 average = GrassBladeTexture.SampleLevel(TerrainSampler, uv, 16.0).rgb;
        s.Albedo *= texel.rgb / max(average, 0.02);
        translucency *= texel.a;
    }
    else if (GrassBlade.y > 0.0)
    {
        const float4 detail = SpectralGrassBladeDetail(across, t, input.objectNormal.y, GrassBlade.y);
        s.Albedo *= detail.rgb;
        translucency *= detail.a;
    }
    s.Alpha = 1.0;
    // Rounded on both faces: the edges tilt outwards whichever side is seen
    s.Normal = normalize((frontFace ? input.normal : -input.normal) + input.tangent);
    s.Roughness = GrassRoughness;
    // Foliage pixels are never metallic, the channel holds how much light passes through (ShadeSurface)
    s.Metallic = saturate(translucency);
    s.AO = input.texcoord.x;
    s.Emission = 0.0;
    s.Reflection = 0.0;
    s.ReflectionAmount = -1.0;
    SurfaceOutput output = WriteSurface(input, s);
    output.w |= 2u; // Foliage lighting: soft wrapped sunlight and the light through the blade
    return output;
}

#endif
)HLSL";
    return header.c_str();
}

const char* Shader::TerrainBuiltInSource()
{
    return R"HLSL(#include "SpectralTerrain.hlsli"
SurfaceOutput PSMain(PSInput input) : SV_Target
{
    return WriteSurface(input, TerrainSurface(input));
}
)HLSL";
}

const char* Shader::TerrainTemplateSource()
{
    return R"HLSL(// A terrain shader: pick it in the Terrain component's "Shader" slot. See Docs/Terrain.md
#include "SpectralTerrain.hlsli"

// Textures and values show up in the Terrain component under the shader
Texture2D SnowTexture;

cbuffer Material : register(b2)
{
    float SnowHeight = 40.0;   // Meters above the terrain's base
    float SnowFade = 8.0;
    float3 SnowColor = float3(0.95, 0.97, 1.0);
};

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    // The standard layer blending, then anything on top
    Surface s = TerrainSurface(input);

    float3 position = TerrainPosition(input);
    float3 ground = TerrainSurfaceNormal(input);
    float snow = saturate((position.y - SnowHeight) / max(SnowFade, 0.01));
    snow *= saturate((ground.y - 0.7) * 5.0); // Not on cliffs
    float3 snowColor = SnowColor * SnowTexture.Sample(TerrainSampler, position.xz * 0.25).rgb;
    s.Albedo = lerp(s.Albedo, snowColor, snow);
    s.Roughness = lerp(s.Roughness, 0.6, snow);

    return WriteSurface(input, s);
}
)HLSL";
}
