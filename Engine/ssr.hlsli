// Shared by SSR_PS (ray trace) and SSRResolve_PS (temporal accumulation), filled by ScreenSpaceReflections.cpp
#include "common.hlsli"

cbuffer SSRConstantBuffer : register(b0)
{
    matrix ViewProjection;          // transposed, used as mul(position, ViewProjection)
    matrix ViewProjectionInverse;   // not transposed, used as mul(ViewProjectionInverse, ndc)
    matrix CurrentToPreviousClip;   // this frame's screen position and depth to last frame's clip space, transposed
    float4 cameraPosition;
    float4 ssrSettings;             // x = intensity, y = max distance, z = thickness, w = 1 if the resolve history is valid
    float4 depthParameters;         // x, y = projection [2][2] and [3][2] for linear depth, z, w = viewport size
    float4 frameData;               // x = frame index, changes the ray jitter every frame so the resolve can average it
};

SamplerState clampSampler : register(s3);

struct PSInput
{
    float4 Pos : SV_Position;
    float2 tex : TEXCOORD0;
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
    const float4 position = mul(ViewProjectionInverse, ndc);
    return position.xyz / position.w;
}

float3 DecodeGBufferNormal(uint4 gbuffer)
{
    return Decode(float2(float(gbuffer.x & 0x0FFFFFF), float(gbuffer.y & 0x0FFFFFF)) / 16777215.0);
}

// Where the surface at this uv and depth was on screen last frame, onScreen is false if it was not visible.
// Goes straight from this frame's screen to last frame's, a detour through world space lost a fraction of a pixel
// far from the origin and the history drifted a little further every frame
float2 PreviousScreenUV(float2 uv, float depth, out bool onScreen)
{
    float4 ndc = float4(uv * 2.0f - 1.0f, depth, 1.0f);
    ndc.y *= -1.0f;
    const float4 previousClip = mul(ndc, CurrentToPreviousClip);
    const float2 previousUV = previousClip.xy / previousClip.w * float2(0.5, -0.5) + 0.5;
    onScreen = previousClip.w > 0.0 && all(previousUV >= 0.0) && all(previousUV <= 1.0);
    return previousUV;
}
