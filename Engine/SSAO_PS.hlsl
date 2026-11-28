#include "common.hlsli"

Texture2D<uint4> gbufferMap : register(t0);
Texture2D depthMap : register(t1);

struct PSInput
{
    float4 Pos : SV_Position;
    float2 tex : TEXCOORD0;
};

#define SampleCount 16

cbuffer PixelConstantBuffer : register(b0)
{
    matrix ViewProjection;          // transposed, used as mul(position, ViewProjection)
    matrix ViewProjectionInverse;   // not transposed, used as mul(ViewProjectionInverse, ndc)
    float4 settings;                // x = bias (world units), y = intensity (power), z = radius (world units, 0 = off)
    float4 depthParameters;         // x, y = projection [2][2] and [3][2] for linear depth, z, w = viewport size
    float4 samples[SampleCount];    // hemisphere kernel around +z, denser toward the center
};

// The depth buffer is reverse-Z, depth = P22 + P32 / viewZ. Works for any near and far clip
float LinearDepth(float depth)
{
    return depthParameters.y / max(depth - depthParameters.x, 0.0000001);
}

float3 ReconstructWorldPosition(float2 uv, float depth)
{
    float4 ndc = float4(uv * 2.0f - 1.0f, depth, 1.0f);
    ndc.y *= -1.0f;
    float4 position = mul(ViewProjectionInverse, ndc);
    return position.xyz / position.w;
}

float3 DecodeNormal(uint4 gbuffer)
{
    const float2 encoded = float2(float(gbuffer.x & 0x0FFFFFF), float(gbuffer.y & 0x0FFFFFF)) / 16777215.0;
    return Decode(encoded);
}

float4 main(PSInput input) : SV_TARGET
{
    const float radius = settings.z;
    const int2 pixel = int2(input.Pos.xy);
    const uint4 gbuffer = gbufferMap.Load(int3(pixel, 0));
    // Sky and disabled SSAO are unoccluded
    if (radius <= 0.0 || gbuffer.w == 0)
    {
        return 1.0;
    }

    const float depth = depthMap.Load(int3(pixel, 0)).r;
    const float3 worldPosition = ReconstructWorldPosition(input.tex, depth);
    const float3 normal = DecodeNormal(gbuffer);
    const float viewDepth = LinearDepth(depth);

    // The kernel is rotated around the normal by a 4x4 repeating pattern, the PBR pass blurs over 4x4 pixels
    // which averages every rotation and removes the noise. A fixed pattern does not flicker between frames
    const uint patternIndex = (pixel.x & 3) + (pixel.y & 3) * 4;
    const float angle = (float(patternIndex) + 0.5) * (6.28318530718 / 16.0);
    const float3 helper = abs(normal.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 baseTangent = normalize(cross(helper, normal));
    const float3 baseBitangent = cross(normal, baseTangent);
    const float3 tangent = baseTangent * cos(angle) + baseBitangent * sin(angle);
    const float3 bitangent = cross(normal, tangent);

    // Start slightly off the surface so flat ground does not occlude itself
    const float3 origin = worldPosition + normal * (radius * 0.02);

    float occlusion = 0.0;
    [unroll]
    for (int i = 0; i < SampleCount; i++)
    {
        const float3 kernel = samples[i].xyz;
        const float3 samplePosition = origin + (tangent * kernel.x + bitangent * kernel.y + normal * kernel.z) * radius;

        float4 clip = mul(float4(samplePosition, 1.0), ViewProjection);
        const float sampleViewDepth = clip.w;
        clip.xy /= clip.w;
        const float2 sampleUV = float2(clip.x * 0.5 + 0.5, clip.y * -0.5 + 0.5);
        const bool onScreen = all(sampleUV > 0.0) && all(sampleUV < 1.0) && sampleViewDepth > 0.0;

        const int2 samplePixel = int2(sampleUV * depthParameters.zw);
        const float sceneViewDepth = LinearDepth(depthMap.Load(int3(samplePixel, 0)).r);

        // Geometry in front of the sample point occludes it. Far away geometry (a wall behind a pole) is faded out
        const float rangeCheck = smoothstep(0.0, 1.0, radius / max(abs(viewDepth - sceneViewDepth), 0.0001));
        const float occluded = sceneViewDepth < sampleViewDepth - settings.x ? 1.0 : 0.0;
        occlusion += onScreen ? occluded * rangeCheck : 0.0;
    }

    const float ao = 1.0 - occlusion / SampleCount;
    return pow(saturate(ao), max(settings.y, 0.0));
}
