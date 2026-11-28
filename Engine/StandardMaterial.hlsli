#ifndef STANDARD_MATERIAL_HLSLI
#define STANDARD_MATERIAL_HLSLI
// The standard material's textures and settings (DefaultMaterial), shared by the G-buffer pass (GBuffer_PS) and the
// transparent pass (Transparent_PS)
#include "common.hlsli"

Texture2D albedoMap : register(t0);
Texture2D normalMap : register(t1);
Texture2D roughnessMap : register(t2);
Texture2D metallicMap : register(t3);
Texture2D aoMap : register(t4);

// Wrapping, point filtered when the material turns off Linear Filtering
SamplerState materialSampler : register(s0);

struct PSInput
{
    float4 position : SV_POSITION;
    half4 color : COLOR;
    float3 worldPos : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float3 tangent : TEXCOORD2;
    float3 binormal : TEXCOORD3;
    float2 texcoord : TEXCOORD4;
};

cbuffer PixelConstantBuffer : register(b1)
{
    float4 data;
    float4 data2;
    float4 materialColor;
    float texelDensity;
    float worldSpaceUV;
    float2 uvOffset;
    float4 data3; // x = dithered alpha
};

struct StandardSurface
{
    float4 Albedo; // sRGB like the textures, a = alpha
    float3 Normal; // World space
    float Roughness;
    float Metallic;
    float AO;
};

StandardSurface SampleStandardMaterial(PSInput input)
{
    StandardSurface s;
    float2 uv = input.texcoord * texelDensity;
    if (worldSpaceUV > 0.5)
    {
        // Planar projection along the dominant normal axis, keeps texel size constant on scaled geometry
        float3 n = abs(normalize(input.normal));
        if (n.y >= n.x && n.y >= n.z)
            uv = input.worldPos.xz * texelDensity;
        else if (n.x >= n.z)
            uv = input.worldPos.zy * texelDensity;
        else
            uv = input.worldPos.xy * texelDensity;
    }
    uv += uvOffset;

    s.Albedo = data2.x > -1.0 ? float4(1, 1, 1, 1) : albedoMap.Sample(materialSampler, uv);
    s.Albedo *= materialColor;

    float3 normal = normalize(input.normal);
    float3 tangent = normalize(input.tangent);
    float3 binormal = normalize(cross(normal.xyz, tangent));
    float3x3 tangentSpaceMatrix = float3x3(tangent, binormal, normal.xyz);

    if (data2.y < 0.0)
    {
        float3 normalSample = normalMap.Sample(materialSampler, uv).xyz * 2.0f - 1.0f;
        // Two channel normal maps (BC5) read blue as 0, z is rebuilt from x and y
        if (normalSample.z <= -0.999)
            normalSample.z = sqrt(saturate(1.0 - dot(normalSample.xy, normalSample.xy)));
        normalSample = normalize(normalSample);

        normal.xyz = normalize(mul(normalSample, tangentSpaceMatrix));
    }
    s.Normal = normal;

    // Metallic here is what the G-buffer stores: 1 - metallic
    if (data2.w > 0)
    {
        if (data.x > -1.0)
        {
            float4 materialProperties = roughnessMap.Sample(materialSampler, uv);

            s.Metallic = 1.0f - materialProperties.r;
            s.Roughness = materialProperties.g;
            s.AO = materialProperties.b;
        }
        else
        {
            s.Metallic = data.x;
            s.AO = data.y;
            s.Roughness = data.z;
        }
    }
    else
    {
        s.AO = data.x > -1.0 ? 1.0f : aoMap.Sample(materialSampler, uv).r;
        s.Metallic = 1.0f - (data.z > -1.0 ? data.z : metallicMap.Sample(materialSampler, uv).r);
        s.Roughness = data.y > -1.0 ? data.y : roughnessMap.Sample(materialSampler, uv).r;
    }
    return s;
}

#endif
