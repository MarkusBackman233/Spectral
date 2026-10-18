#include "common.hlsli"
Texture2D albedoMap : register(t0);

struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
    nointerpolation uint instanceID : TEXCOORD1;
    float3 normal : NORMAL;
    float distanceToCenter : TEXCOORD2;
};

SamplerState samplerState : register(s0);
SamplerComparisonState cmpSampler : register(s1);
SamplerState cubeSampler : register(s2);
SamplerState clampSampler : register(s3);
#define PI 3.14159265


cbuffer ViewConstantBuffer : register(b0)
{
    float3 cameraRight;
    float unused1;
    float3 cameraUp;
    float unused2;
    float3 cameraForward;
    float unused3;
};

float Hash(float n)
{
    return frac(sin(n) * 43758.5453123);
}

float3 RandomColor(uint id)
{
    float3 color;

    color.r = Hash(id * 12.9898f + 1.0f);
    color.g = Hash(id * 78.233f + 2.0f);
    color.b = Hash(id * 37.719f + 3.0f);

    return color;
}

uint4 main(PS_INPUT input) : SV_TARGET
{
    
    float4 sample = albedoMap.SampleLevel(samplerState, input.uv, 0.0);
    clip(sample.a - 0.01);

    // UV -> [-1,1]
    float2 p = input.uv * 2.0f - 1.0f;
    p.y = -p.y;
    
    float r2 = dot(p, p);
    
    // Clip outside sphere
    clip(1.0f - r2);
    
    // Hemisphere Z
    float z = sqrt(1.0f - r2);
    
    // Billboard-local normal
    float3 localNormal = float3(p.x, p.y, z);
    
    // Convert to world space
    float3 worldNormal =
        localNormal.x * cameraRight +
        localNormal.y * cameraUp +
        localNormal.z * cameraForward;

    worldNormal = normalize(worldNormal);
    //float3 randomColor = RandomColor(input.instanceID);
    //return CreateGBuffer(
    //    normalize(input.normal),
    //    sample.xyz,
    //    0.97,
    //    1.0,
    //    1.0,
    //    1
    //);
    float ao = saturate(input.distanceToCenter / 5.0f);
    
    return CreateGBuffer(
        normalize(normalize(input.normal)*0.5 + worldNormal*0.5),
        sample.xyz,
        0.8,
        1.0,
        ao,
        1
    );
}