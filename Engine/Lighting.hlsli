#ifndef LIGHTING_HLSLI
#define LIGHTING_HLSLI
// The deferred lighting (PBR_PS) as functions: ShadeSurface lights one surface point. PBR_PS calls it for every pixel
// of the G-buffer, the transparent pass (Transparent_PS, project shaders with SPECTRAL_TRANSPARENT) for its surfaces.
// Defining LIGHTING_FORWARD moves every resource 32 texture, 5 sampler and 3 constant buffer registers up, so a
// material's own textures and constants keep t0..t31, s0..s4 and b0..b2. It also leaves out what only exists for
// G-buffer pixels (G-buffer, depth, SSAO, screen space reflections). PbrRender binds both register sets
#include "common.hlsli"

#ifdef LIGHTING_FORWARD
#define LIGHTING_REGISTER(deferred, forward) register(forward)
#else
#define LIGHTING_REGISTER(deferred, forward) register(deferred)
#endif

#ifndef LIGHTING_FORWARD
Texture2D<uint4> gbufferMap: register(t0);
Texture2D depthMap : register(t1);
Texture2D positionMap : register(t2);
Texture2D SSAOMap : register(t7);
Texture2D reflectionMap : register(t10); // ScreenSpaceReflections, premultiplied: rgb = color * confidence, a = confidence
#endif
Texture2DArray shadowDepthMap : LIGHTING_REGISTER(t3, t35); // sun shadow cascades
TextureCube iradianceMap : LIGHTING_REGISTER(t4, t36);
TextureCube specularMap : LIGHTING_REGISTER(t5, t37);
Texture2D specularIntegrationMap : LIGHTING_REGISTER(t6, t38);
Texture2DArray spotShadowMaps : LIGHTING_REGISTER(t8, t40);
TextureCubeArray pointShadowMaps : LIGHTING_REGISTER(t9, t41);
// Reflection probes (ReflectionProbeManager), one cube per probe slot. Standard D3D cube layout, sampled with real directions
TextureCubeArray probeIrradianceMaps : LIGHTING_REGISTER(t11, t43); // already divided by pi
TextureCubeArray probeSpecularMaps : LIGHTING_REGISTER(t12, t44);   // roughness * 7 = mip, like specularMap
// GI volume (IrradianceVolumeManager), the layouts are in IrradianceVolume.hlsli
Texture2D<float4> volumeIrradianceMap : LIGHTING_REGISTER(t13, t45);
Texture2D<float2> volumeDistanceMap : LIGHTING_REGISTER(t14, t46);
StructuredBuffer<uint> volumeSides : LIGHTING_REGISTER(t15, t47);
StructuredBuffer<uint2> volumeChunks : LIGHTING_REGISTER(t16, t48);
StructuredBuffer<uint> volumeEntries : LIGHTING_REGISTER(t17, t49);
StructuredBuffer<uint4> volumeCells : LIGHTING_REGISTER(t18, t50);


SamplerState samplerState : LIGHTING_REGISTER(s0, s5);
SamplerComparisonState cmpSampler : LIGHTING_REGISTER(s1, s6);
SamplerState cubeSampler : LIGHTING_REGISTER(s2, s7);
SamplerState clampSampler : LIGHTING_REGISTER(s3, s8);

#define PointLight 0.0f
#define DirectionalLight 1.0f
#define SpotLight 2.0f

#define lightType  additionalData.x
#define lightAttenuation  additionalData.y
#define lightCosInner  additionalData.z
#define lightCosOuter  additionalData.w
#define lightShadowSlot  shadowData.x
/*
SamplerState anisotropicSampler
{
    Filter = ANISOTROPIC;
    MaxAnisotropy = 16;
    AddressU = Wrap;
    AddressV = Wrap;
    BorderColor = float4(10000, 10000, 10000, 10000);
};

SamplerState clampSampler
{
    Filter = MIN_MAG_MIP_LINEAR;
    AddressU = Clamp;
    AddressV = Clamp;
    BorderColor = float4(10000, 10000, 10000, 10000);
};
*/

#define RENDER_MODE_DEFAULT 0
#define RENDER_MODE_UNLIT 1
#define RENDER_MODE_LIGHTING 2  // every surface plain grey, only the light shows
#define RENDER_MODE_INDIRECT 3  // only the diffuse light from the GI volume, reflection probes and the sky, on white

struct Light
{
    float4 position; // w = range, point and spot lights reach exactly this far
    float4 direction;
    float4 color;
    float4 additionalData; // x = lightType, y = attenuation, z = cos inner cone, w = cos outer cone
    float4 shadowData; // x = shadow slot (-1 = none), y = near clip, z = far clip, w = texel size per distance
};

cbuffer GlobalPixelConstantBuffer : LIGHTING_REGISTER(b0, b3)
{
    matrix ViewProjection;
    matrix LightProjection;
    
    matrix Projection;
    
    matrix ViewProjectionInverse;
    matrix ProjectionInverse;
    
    float4 ambientLighting;
    float4 fogColor;
    float3 cameraPosition;
    unsigned int numLights;
    float4 gamma;
    
    Light lights[50];
    matrix spotShadowMatrices[8];

    float4 depthParameters;         // x, y = projection [2][2] and [3][2] for linear depth, z, w = viewport size

    float4 probeCenters[64];        // xyz = center, highest priority first, then the smallest (ReflectionProbeManager::MaxProbes)
    float4 probeExtents[64];        // xyz = half size (sphere: x = radius), w = 1 for a sphere
    float4 probeData[64];           // x = cube array slot, y = intensity, z = blend distance
    float4 probeCaptureOffsets[64]; // xyz = capture point - center, w = 1 for parallax correction
    float4 probeSettings;           // x = probe count, y = 1 to leave out ambient light, z = 1 while capturing a probe

    float4 volumeOrigin;            // GI volume: xyz = first probe, w = finest spacing
    float4 volumeCounts;            // xyz = chunks per axis, w = 1 when baked
    float4 volumeSettings;          // x = intensity, y = side map voxels per cell edge (0 = none), z = finest cells per chunk edge
    float4 volumeBoxMin;            // the volume's box: full strength inside, fading over a probe spacing outside
    float4 volumeBoxMax;

    matrix sunCascadeMatrices[4];
    float4 sunCascadeSpheres[4];    // xyz = center, w = radius
    float4 sunCascadeTexels;        // world size of a shadow texel per cascade
    float4 sunShadowSettings;       // x = shadow distance, y = 1 if there is a sun shadow, z = slice every cascade reads (-1 = its own)
    
    uint renderMode;
    float unused1;
    float unused2;
    float unused3;
    
};

#define PI 3.14159265



float DistributionGGX(float3 N, float3 H, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    
    float nom = a2;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    denom = PI * denom * denom;
    
    return nom / denom;
}

float GeometrySchlickGGX(float ndotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;

    float nom = ndotV;
    float denom = ndotV * (1.0 - k) + k;

    return nom / denom;
}

float GeometrySmith(float nDotV, float nDotL, float roughness)
{
    float ggx2 = GeometrySchlickGGX(nDotV, roughness);
    float ggx1 = GeometrySchlickGGX(nDotL, roughness);
    
    return ggx1 * ggx2;
}

float3 FresnelSchlick(float cosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * pow((1.0 + 0.000001) - cosTheta, 5.0);
}

float3 FresnelSchlickRoughness(float cosTheta, float3 F0, float roughness)
{
    return F0 + (max(float3(roughness, roughness, roughness), F0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float3 computeReflectance(float3 N, float3 V, float3 F0, float3 albedo, float3 L, float3 H, float3 light_col, float intensity, float metallic, float roughness)
{
    float3 radiance = light_col * intensity;

    float nDotV = max(dot(N, V), 0.0);
    float nDotL = max(dot(N, L), 0.0);
    float hDotV = max(dot(H, V), 0.0);

    // Fresnel depends on the half vector, the geometry term and the denominator on the normal
    float3 F = FresnelSchlick(hDotV, F0);

    float3 kS = F;
    float3 kD = 1.0f - kS;
    kD *= 1.0 - metallic;

    // A perfectly smooth surface makes the GGX distribution 0 / 0 (NaN) where N and H line up
    roughness = max(roughness, 0.045);
    float3 nominator = DistributionGGX(N, H, roughness) * GeometrySmith(nDotV, nDotL, roughness) * F;
    float denominator = 4 * nDotV * nDotL + 0.00001;
    float3 specular = nominator / denominator;

    float3 diffuse_radiance = kD * albedo / PI;
    
    return (diffuse_radiance + specular) * radiance * nDotL;

}

// Sunlight glinting off blades and leaves. Thin foliage is seen edge on nearly everywhere, where the plain BRDF divides
// by a tiny N.V and Schlick's grazing Fresnel goes to 1: fields took on a grey, metallic sheen. The view term is kept
// away from 0 and only a little of the grazing rise is left
float3 FoliageSpecular(float3 N, float3 V, float3 L, float roughness)
{
    const float3 H = normalize(V + L);
    const float nDotL = saturate(dot(N, L));
    const float nDotV = max(dot(N, V), 0.35);
    const float hDotV = saturate(dot(H, V));
    roughness = max(roughness, 0.3);
    const float F = 0.03 + 0.12 * pow(1.0 - hDotV, 5.0);
    const float specular = DistributionGGX(N, H, roughness) * GeometrySmith(nDotV, nDotL, roughness) * F / (4.0 * nDotV * max(nDotL, 0.05));
    return specular * nDotL;
}

// One light on foliage (grass, leaves): wrapped instead of the BRDF (blades and leaves face every way and light scatters
// inside them), the light passing through from behind and a soft sheen. radiance is the light's color * intensity at the
// surface, shadows included. The sun and point / spot lights all go through here, so a lamp lights a field like the sun
static float3 FoliageLight(float3 normal, float3 viewDir, float3 lightDirection, float3 radiance, float3 albedo, float translucency, float ao, float roughness)
{
    const float wrap = pow(dot(normal, lightDirection) * 0.5 + 0.5, 2.0);
    // Forward scattering: brightest when looking through the blade towards the light, a little on any side the light
    // reaches from behind
    const float towardsLight = saturate(dot(-viewDir, lightDirection));
    const float through = pow(towardsLight, 4.0) * 3.0 + saturate(-dot(normal, lightDirection)) * 0.5;
    return (albedo * (wrap + through * translucency) + FoliageSpecular(normal, viewDir, lightDirection, roughness)) * radiance * ao;
}

// One sun cascade. The sample is moved along the normal by a couple of the cascade's texels, which grow with every
// cascade, so a flat surface doesn't shadow itself in the far cascades and the near ones stay tight
float SunCascadeShadow(uint cascade, float3 worldPosition, float3 normal)
{
    const float3 offsetPosition = worldPosition + normal * (sunCascadeTexels[cascade] * 2.0);
    float4 lpos = mul(float4(offsetPosition, 1.0), sunCascadeMatrices[cascade]);
    lpos.xyz /= lpos.w;
    // Outside the shadow map is lit. One return at the end, early returns around unrolled loops make the compiler warn
    const bool outside = lpos.x < -1.0f || lpos.x > 1.0f ||
        lpos.y < -1.0f || lpos.y > 1.0f ||
        lpos.z < 0.0f || lpos.z > 1.0f;
    const float2 uv = float2(lpos.x * 0.5 + 0.5, lpos.y * -0.5 + 0.5);

    float shadowWidth, shadowHeight, slices;
    shadowDepthMap.GetDimensions(shadowWidth, shadowHeight, slices);
    const float2 texelSize = 1.0 / float2(shadowWidth, shadowHeight);

    // Probe captures read the bake shadow (ShadowManager::BakeCascadeSlice) for every cascade
    const float slice = sunShadowSettings.z >= 0.0 ? sunShadowSettings.z : (float) cascade;
    float shadowLevel = 0.0;
    // 4x4 taps at half texel offsets (-1.5 to +1.5). Each comparison sample is bilinear over 2x2 texels,
    // together they make a smooth 5x5 filter. Whole texel offsets line up with the texels and leave stair steps
    [unroll]
    for (int y = 0; y < 4; y++)
    {
        [unroll]
        for (int x = 0; x < 4; x++)
        {
            shadowLevel += shadowDepthMap.SampleCmpLevelZero(cmpSampler, float3(uv + (float2(x, y) - 1.5) * texelSize, slice), lpos.z);
        }
    }
    return outside ? 1.0 : shadowLevel * 0.0625; // 1 / 16
}

// The smallest cascade whose sphere holds the point, blended into the next one over the outer 20% so the change in
// sharpness has no visible line. Shadows fade out over the last 10% of the shadow distance
float SunShadow(float3 worldPosition, float3 normal)
{
    float shadow = 1.0;
    [branch]
    if (sunShadowSettings.y > 0.5)
    {
        uint cascade = 4;
        float blend = 0.0;
        [unroll]
        for (uint i = 0; i < 4; i++)
        {
            const float relative = length(worldPosition - sunCascadeSpheres[i].xyz) / sunCascadeSpheres[i].w;
            if (cascade == 4 && relative < 1.0)
            {
                cascade = i;
                blend = saturate((relative - 0.8) / 0.2);
            }
        }
        if (cascade < 4)
        {
            shadow = SunCascadeShadow(cascade, worldPosition, normal);
            if (blend > 0.0 && cascade < 3)
            {
                shadow = lerp(shadow, SunCascadeShadow(cascade + 1, worldPosition, normal), blend);
            }
            else if (cascade == 3)
            {
                shadow = lerp(shadow, 1.0, blend);
            }
        }
        const float distanceFade = saturate((length(worldPosition - cameraPosition) - sunShadowSettings.x * 0.9) / (sunShadowSettings.x * 0.1));
        shadow = lerp(shadow, 1.0, distanceFade);
    }
    return shadow;
}

// Moves the sample toward the surface normal by about a texel of the light's shadow map, which grows with the distance to the light.
// Keeps flat surfaces from shadowing themselves without a large depth bias
float3 ShadowNormalOffset(Light light, float3 worldPosition, float3 normal)
{
    const float distanceToLight = length(worldPosition - light.position.xyz);
    return worldPosition + normal * (distanceToLight * light.shadowData.w * 1.5);
}

// Attenuation / distance^2 never reaches zero, so a light used to reach a little past its shadow map and through the walls
// behind it. This fades it to exactly zero at the range the shadow map covers, and barely changes it closer in
float RangeFalloff(float distanceSquared, float range)
{
    const float ratio = distanceSquared / (range * range);
    const float window = saturate(1.0 - ratio * ratio);
    return window * window;
}

float SpotShadowCalculation(Light light, float3 worldPosition, float3 normal)
{
    const uint slot = (uint) light.lightShadowSlot;
    float4 lpos = mul(float4(ShadowNormalOffset(light, worldPosition, normal), 1.0), spotShadowMatrices[slot]);
    lpos.xyz /= lpos.w;
    // Outside the cone the spot light adds nothing anyway
    const bool outside = lpos.w <= 0.0 || lpos.x < -1.0f || lpos.x > 1.0f || lpos.y < -1.0f || lpos.y > 1.0f || lpos.z < 0.0f || lpos.z > 1.0f;
    const float2 uv = float2(lpos.x * 0.5 + 0.5, lpos.y * -0.5 + 0.5);

    float shadowWidth, shadowHeight, slices;
    spotShadowMaps.GetDimensions(shadowWidth, shadowHeight, slices);
    const float2 texelSize = 1.0 / float2(shadowWidth, shadowHeight);

    // Same 4x4 half texel kernel as the sun
    float shadowLevel = 0.0;
    [unroll]
    for (int y = 0; y < 4; y++)
    {
        [unroll]
        for (int x = 0; x < 4; x++)
        {
            shadowLevel += spotShadowMaps.SampleCmpLevelZero(cmpSampler, float3(uv + (float2(x, y) - 1.5) * texelSize, slot), lpos.z);
        }
    }
    return outside ? 1.0 : shadowLevel * 0.0625; // 1 / 16
}

float PointShadowCalculation(Light light, float3 worldPosition, float3 normal)
{
    const float3 toPoint = ShadowNormalOffset(light, worldPosition, normal) - light.position.xyz;
    const float3 absToPoint = abs(toPoint);
    // Each cube face is a 90 degree perspective view, its view depth is the largest axis
    const float viewDepth = max(absToPoint.x, max(absToPoint.y, absToPoint.z));
    const float nearClip = light.shadowData.y;
    const float farClip = light.shadowData.z;
    // Reverse-Z perspective depth, 1 at the near clip and 0 at the far clip. Past the far clip nothing was drawn, so it is lit
    const float depth = max(nearClip / (farClip - nearClip) * (farClip / max(viewDepth, nearClip) - 1.0), 0.0);

    // 4x4 grid in the plane across the sample direction, at half texel offsets like the 2D kernels.
    // The direction is scaled so its largest axis is 1, then a step of one texel on the cube face is shadowData.w
    const float3 direction = toPoint / max(viewDepth, 0.0001);
    const float3 unitDirection = normalize(toPoint);
    const float3 axisA = absToPoint.x < absToPoint.y ? float3(1, 0, 0) : float3(0, 1, 0);
    const float3 tangent = normalize(cross(unitDirection, axisA));
    const float3 bitangent = cross(unitDirection, tangent);
    const float texel = light.shadowData.w;
    const float slot = light.lightShadowSlot;

    float shadowLevel = 0.0;
    [unroll]
    for (int y = 0; y < 4; y++)
    {
        [unroll]
        for (int x = 0; x < 4; x++)
        {
            const float3 offset = (tangent * (x - 1.5) + bitangent * (y - 1.5)) * texel;
            shadowLevel += pointShadowMaps.SampleCmpLevelZero(cmpSampler, float4(direction + offset, slot), depth);
        }
    }
    return shadowLevel * 0.0625; // 1 / 16
}

#ifndef LIGHTING_FORWARD
struct VVSOutput
{
    float4 Pos : SV_Position;
    float2 texcoord : TEXCOORD0;
};

float3 ReconstructWorldPosition(float2 uv, float depth)
{
    float4 ndc = float4(uv * 2.0f - 1.0f, depth, 1.0f);
    ndc.y *= -1.0f;

    float4 viewPos = mul(ViewProjectionInverse, ndc);
    viewPos.xyz /= viewPos.w;

    return viewPos.xyz;
}

// The depth buffer is reverse-Z, depth = P22 + P32 / viewZ. Works for any near and far clip
float LinearDepth(float depth)
{
    return depthParameters.y / max(depth - depthParameters.x, 0.0000001);
}

float3 DecodeGBufferNormal(uint4 gbuffer)
{
    return Decode(float2(float(gbuffer.x & 0x0FFFFFF), float(gbuffer.y & 0x0FFFFFF)) / 16777215.0);
}

// SSAO_PS rotates its kernel in a 4x4 pixel pattern, averaging a 4x4 block removes that noise.
// Neighbours at a different depth (another object) are left out so occlusion does not bleed over edges
float BlurredSSAO(int2 pixel, float viewDepth)
{
    float sum = 0.0;
    float weight = 0.0;
    [unroll]
    for (int y = -2; y < 2; y++)
    {
        [unroll]
        for (int x = -2; x < 2; x++)
        {
            const int3 neighbour = int3(pixel + int2(x, y), 0);
            const float neighbourDepth = LinearDepth(depthMap.Load(neighbour).r);
            const float w = saturate(1.0 - abs(neighbourDepth - viewDepth) / (viewDepth * 0.03 + 0.05)) + 0.0001;
            sum += SSAOMap.Load(neighbour).r * w;
            weight += w;
        }
    }
    return sum / weight;
}

#endif

#ifdef LIGHTING_FORWARD
// The opaque scene's depth (reverse-Z, 0 = nothing drawn) behind transparent surfaces, read while they draw
Texture2D sceneDepthMap : register(t33);

// The lit opaque scene (HDR, linear) behind transparent surfaces. Only bound for project shaders (DeferredPipeline)
Texture2D sceneColorMap : register(t51);

float3 SceneColorAt(float2 pixel)
{
    return sceneColorMap.Load(int3(pixel, 0)).rgb;
}

// World position of the opaque surface at a pixel, false where there is none (sky)
bool SceneWorldPositionAt(float2 pixel, out float3 position)
{
    const float depth = sceneDepthMap.Load(int3(pixel, 0)).r;
    float4 ndc = float4(pixel / depthParameters.zw * 2.0 - 1.0, depth, 1.0);
    ndc.y *= -1.0;
    const float4 world = mul(ViewProjectionInverse, ndc);
    position = world.xyz / world.w;
    return depth > 0.0 && abs(world.w) > 1e-8;
}
#endif

// ---- GI volume, see IrradianceVolume.hlsli
#define GI_ORIGIN volumeOrigin
#define GI_CHUNKS volumeCounts.xyz
#define GI_CHUNK_CELLS volumeSettings.z
#define GI_SIDE_RESOLUTION volumeSettings.y
#define GI_BOX_MIN volumeBoxMin.xyz
#define GI_BOX_MAX volumeBoxMax.xyz
#define GI_INTENSITY volumeSettings.x
#define GI_BAKED (volumeCounts.w > 0.5)
#include "IrradianceVolume.hlsli"

// Light reaching a surface, split so transparent surfaces can keep their reflections at any opacity
struct LitColor
{
    float3 Diffuse;     // Direct lights, diffuse environment light and fog
    float3 Specular;    // Environment reflections (probes, sky, screen space), weighted by Fresnel
    float3 Environment; // The same reflected light before weighting, for shaders that weight it themselves
};

// The deferred lighting of one surface point. albedo is linear. ssao and reflection (premultiplied screen space
// reflection) are 1 and 0 where there are none (transparent surfaces)
LitColor ShadeSurface(float3 worldPosition, float3 normal, float3 albedo, float roughness, float metallic, float ao, float ssao, float4 reflection, bool foliage)
{
    LitColor result;
    result.Specular = 0.0;
    result.Environment = 0.0;
    // Foliage (tree billboards, grass) is never metallic: its metallic channel holds how much light passes through it
    float translucency = 0.0;
    if (foliage)
    {
        translucency = metallic;
        metallic = 0.0;
    }
    if (renderMode == RENDER_MODE_UNLIT)
    {
        result.Diffuse = albedo * saturate(dot(normalize(float3(1, 1, 1)), normal) * 0.5 + 0.5) * 8.0f;
        return result;
    }
    if (renderMode == RENDER_MODE_LIGHTING)
    {
        albedo = 0.5;
        metallic = 0.0;
        ao = 1.0;
    }

    const bool capturingProbe = probeSettings.z > 0.5;
    float3 viewDir = normalize(cameraPosition - worldPosition);
    float3 F0 = lerp(float3(0.03, 0.03, 0.03), albedo, metallic);
    float shadow = SunShadow(worldPosition.xyz, normal);

    float3 brdfRec = float3(0.0, 0.0, 0.0);

    for (uint i = 0; i < numLights; i++)
    {
        if (lights[i].lightType == PointLight)
        {
            float3 distance = worldPosition.xyz - lights[i].position.xyz;

            float distanceSquared = max(dot(distance, distance), 0.0001);
            float intensity = lights[i].lightAttenuation / distanceSquared * RangeFalloff(distanceSquared, lights[i].position.w);

            float3 lightDirection = normalize(lights[i].position.xyz - worldPosition.xyz);

            if (lights[i].lightShadowSlot >= 0.0 && intensity > 0.0001)
            {
                // Foliage normals point every way, offsetting along them sank half the blades into the ground's
                // shadow: towards the light instead
                intensity *= PointShadowCalculation(lights[i], worldPosition.xyz, foliage ? lightDirection : normal.xyz);
            }

            if (foliage)
            {
                brdfRec += FoliageLight(normal, viewDir, lightDirection, lights[i].color.xyz * intensity, albedo.rgb, translucency, ao, roughness);
                continue;
            }
            float3 H = normalize(viewDir + lightDirection);
            brdfRec += computeReflectance(normal.xyz, viewDir, F0, albedo.rgb, lightDirection, H, lights[i].color.xyz, intensity, metallic, roughness);

        }
        else if (lights[i].lightType == SpotLight)
        {
            float3 distance = worldPosition.xyz - lights[i].position.xyz;
            float distanceSquared = max(dot(distance, distance), 0.0001);
            float3 lightDirection = normalize(lights[i].position.xyz - worldPosition.xyz);

            // Full strength inside the inner cone, smooth fade to nothing at the outer cone
            const float cosAngle = dot(-lightDirection, normalize(lights[i].direction.xyz));
            const float cone = saturate((cosAngle - lights[i].lightCosOuter) / max(lights[i].lightCosInner - lights[i].lightCosOuter, 0.0001));
            float intensity = lights[i].lightAttenuation / distanceSquared * cone * cone * RangeFalloff(distanceSquared, lights[i].position.w);

            if (lights[i].lightShadowSlot >= 0.0 && intensity > 0.0001)
            {
                intensity *= SpotShadowCalculation(lights[i], worldPosition.xyz, foliage ? lightDirection : normal.xyz);
            }

            if (foliage)
            {
                brdfRec += FoliageLight(normal, viewDir, lightDirection, lights[i].color.xyz * intensity, albedo.rgb, translucency, ao, roughness);
                continue;
            }
            float3 H = normalize(viewDir + lightDirection);
            brdfRec += computeReflectance(normal.xyz, viewDir, F0, albedo.rgb, lightDirection, H, lights[i].color.xyz, intensity, metallic, roughness);
        }
        else if (lights[i].lightType == DirectionalLight && !foliage) // Foliage has its own sunlight, below
        {
            float3 lightDirection = normalize(-lights[i].direction.xyz);
            float intensity = lights[i].lightAttenuation;

            float3 H = normalize(viewDir + lightDirection);

            brdfRec += computeReflectance(
                normal.xyz,
                viewDir,
                F0,
                albedo.rgb,
                lightDirection,
                H,
                lights[i].color.xyz,
                intensity,
                metallic,
                roughness
            ) * shadow * 0.025;
        }
    }



    float NdotV = max(dot(viewDir, normal), 0.0);
    float3 reflectionUnNormalized = reflect(-viewDir, normal);

    // Environment light: reflection probes inside their boxes and spheres, the sky everywhere else.
    // Probes are sorted by priority, then smallest first, each one takes its share of what the ones before left
    float3 probeSpecular = 0.0;
    float3 probeIrradiance = 0.0;
    float probeWeight = 0.0;
    const float3 reflectionDirection = normalize(reflectionUnNormalized);
    for (uint p = 0; p < (uint) probeSettings.x; p++)
    {
        // Full strength up to and on the box faces, fading out over the blend distance outside them. A box that
        // matches a room has the room's floor, walls and ceiling on its faces, fading in from the faces left them unlit
        const float3 local = worldPosition - probeCenters[p].xyz;
        const bool sphere = probeExtents[p].w > 0.5;
        const float outsideDistance = sphere ? max(length(local) - probeExtents[p].x, 0.0) : length(max(abs(local) - probeExtents[p].xyz, 0.0));
        if (outsideDistance < probeData[p].z && probeWeight < 0.999)
        {
            const float weight = (1.0 - outsideDistance / probeData[p].z) * (1.0 - probeWeight);
            const float slot = probeData[p].x;
            const float intensity = probeData[p].y;

            // Parallax correction: the probe saw the room from its capture point, so the reflection is looked up where
            // the reflected ray leaves the box or sphere, as seen from there. Without it reflections slide over the walls
            // as you move. Probes without it are used like a sky, for open areas that don't have walls to match
            float3 boxDirection = reflectionDirection;
            [branch]
            if (probeCaptureOffsets[p].w > 0.5)
            {
                if (sphere)
                {
                    const float radius = probeExtents[p].x;
                    const float3 inside = length(local) > radius ? local * (radius / length(local)) : local;
                    const float b = dot(inside, reflectionDirection);
                    const float exitDistance = -b + sqrt(max(b * b - (dot(inside, inside) - radius * radius), 0.0));
                    boxDirection = inside + reflectionDirection * exitDistance - probeCaptureOffsets[p].xyz;
                }
                else
                {
                    const float3 boxLocal = clamp(local, -probeExtents[p].xyz, probeExtents[p].xyz);
                    const float3 rayDirection = abs(reflectionDirection) < 0.00001 ? 0.00001 : reflectionDirection;
                    const float3 exits = (sign(rayDirection) * probeExtents[p].xyz - boxLocal) / rayDirection;
                    const float exitDistance = min(exits.x, min(exits.y, exits.z));
                    boxDirection = boxLocal + rayDirection * exitDistance - probeCaptureOffsets[p].xyz;
                }
            }

            probeSpecular += probeSpecularMaps.SampleLevel(cubeSampler, float4(boxDirection, slot), roughness * 7.0).rgb * (weight * intensity);
            float3 irradiance = probeIrradianceMaps.SampleLevel(cubeSampler, float4(normal, slot), 0).rgb;
            if (foliage) irradiance += probeIrradianceMaps.SampleLevel(cubeSampler, float4(-normal, slot), 0).rgb * 0.8;
            probeIrradiance += irradiance * (weight * intensity);
            probeWeight += weight;
        }
    }

    float3 skyIrradiance = iradianceMap.SampleLevel(samplerState, normal, 0).rgb / PI;
    if (foliage) skyIrradiance += iradianceMap.SampleLevel(samplerState, -normal, 0).rgb / PI * 0.8;
    // Diffuse light from the GI volume. Where there is none, reflection probes and the sky as before
    float volumeWeight;
    const float3 volumeIrradiance = SampleIrradianceVolume(worldPosition, normal, viewDir, foliage ? 0.8 : 0.0, volumeWeight);

    // Reflections are dimmed by how much light actually gets here compared to the diffuse light of what they were
    // captured from (Unreal's reflection normalization). Without it a closed room's floor reflected the bright sky at
    // grazing angles, and a reflection probe box reaching through a wall showed the lit room in the dark one next door.
    // Probes were baked with the volume's light, near their capture point it stays about the same
    const float3 environmentIrradiance = probeIrradiance + skyIrradiance * (1.0 - probeWeight);
    const float environmentLuminance = dot(environmentIrradiance, float3(0.2126, 0.7152, 0.0722));
    const float volumeLuminance = dot(volumeIrradiance, float3(0.2126, 0.7152, 0.0722));
    const float reflectionVisibility = lerp(1.0, saturate(volumeLuminance / max(environmentLuminance, 0.0001)), volumeWeight);
    float3 specularSample = (probeSpecular + specularMap.SampleLevel(samplerState, -reflectionUnNormalized, roughness * 7.0).rgb * (1.0 - probeWeight)) * reflectionVisibility;
    float3 iradiance = lerp(environmentIrradiance, volumeIrradiance, volumeWeight);
    // The scene's flat ambient light (Scene Settings: color, w = intensity). It was uploaded but never read, so the
    // color picker did nothing. Added like Unity's flat ambient, still darkened by SSAO and the occlusion map below
    iradiance += ambientLighting.rgb * ambientLighting.w;
    // First bounce of a probe capture: direct light only
    if (probeSettings.y > 0.5)
    {
        specularSample = 0.0;
        iradiance = 0.0;
    }
    // Ambient occlusion darkens the environment reflection, screen space reflections already see the real occluders
    specularSample *= ssao;
    specularSample = specularSample * (1.0 - reflection.a) + reflection.rgb;
    result.Environment = specularSample * max(ao, 0.3);


    float4 brdfTerm = specularIntegrationMap.SampleLevel(clampSampler, float2(NdotV, 1-roughness), 0);
    // Split sum: the integration map already holds the Fresnel falloff, so it scales F0. Passing the
    // roughness adjusted Fresnel here counted it twice, 2-3x too much sky on ground seen at grazing angles
    const float3 environmentBRDF = F0 * brdfTerm.x + brdfTerm.y;
    float3 specular = specularSample * environmentBRDF;
    // SSAO only darkens ambient light, direct lights and their shadows already handle occlusion
    iradiance *= ssao;

    // Light reflected by the environment term isn't diffused
    float3 kS = environmentBRDF;
    float3 kD = (1.0 - kS) * (1.0 - metallic);

    // Occlusion darkens the reflected sky too, otherwise cracks and corners shine with sky reflections
    iradiance *= max(ao, 0.3);
    specular *= max(ao, 0.3);
    if (renderMode == RENDER_MODE_INDIRECT)
    {
        result.Diffuse = iradiance;
        return result;
    }
    float3 albedoByDiffuse = kD * albedo.rgb * iradiance.rgb;



    float fogHeightMultiplier = clamp(smoothstep(0.0, 1.0, (50.0f - worldPosition.y) * 0.02), 0.0f, 1.0f);
    // Distance from the camera in world units. ComputeViewDepth assumes a standard depth buffer with fixed clip planes,
    // with the reverse-Z depth buffer it returned about 0.1 for nearly every pixel, so there was no fog
    float viewDistance = length(worldPosition - cameraPosition);
    float fogFactor = (1.0 - exp(-pow(fogColor.a * viewDistance, 2.0)));
    float3 fog = iradianceMap.SampleLevel(samplerState, -viewDir, 0).rgb * fogFactor/* * fogHeightMultiplier*/ * fogColor.xyz;
    // Fog depends on the distance to the viewer, the probe's capture point isn't where it will be seen from
    if (capturingProbe) fog = 0.0;


    if (foliage)
    {
        // Sunlight on foliage: wrapped instead of the BRDF (leaves and blades face every way and light scatters inside
        // them), a soft sheen, and the light passing through from behind. Point and spot lights are in brdfRec, through
        // the same FoliageLight
        float3 sun = float3(0, 0, 0);
        for (uint i = 0; i < numLights; i++)
        {
            if (lights[i].lightType == DirectionalLight)
            {
                float3 lightDirection = normalize(-lights[i].direction.xyz);
                float intensity = lights[i].lightAttenuation;
                // Every directional light adds up, and foliage is shadowed like everything else
                const float3 radiance = lights[i].color.xyz * intensity * 0.025 * shadow;
                sun += FoliageLight(normal, viewDir, lightDirection, radiance, albedo.rgb, translucency, ao, roughness);
            }
        }

        result.Diffuse = albedoByDiffuse + brdfRec + sun + fog;
        // A rough sky reflection over a whole blade washed the fields out to blue grey
        result.Specular = specular * 0.2;
        return result;
    }


    result.Diffuse = albedoByDiffuse + brdfRec + fog;
    result.Specular = specular;
    return result;
}

#ifdef LIGHTING_FORWARD
// The lighting's macros stay out of the shaders that include this (a project shader may have its own PI)
#undef PI
#undef PointLight
#undef DirectionalLight
#undef SpotLight
#undef lightType
#undef lightAttenuation
#undef lightCosInner
#undef lightCosOuter
#undef lightShadowSlot
#undef GI_ORIGIN
#undef GI_CHUNKS
#undef GI_CHUNK_CELLS
#undef GI_SIDE_RESOLUTION
#undef GI_BOX_MIN
#undef GI_BOX_MAX
#undef GI_INTENSITY
#undef GI_BAKED
#endif

#endif
