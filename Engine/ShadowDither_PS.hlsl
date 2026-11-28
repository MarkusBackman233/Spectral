#include "common.hlsli"

// Shadow depth of materials with dithered alpha: the same screen door pattern as GBuffer_PS, in shadow map texels,
// so the filtered shadow is as dark as the material is opaque
Texture2D albedoMap : register(t0);
SamplerState samplerState : register(s0);

cbuffer ShadowDitherBuffer : register(b1)
{
    float4 materialColor;
    float texelDensity;
    float worldSpaceUV;
    float2 uvOffset;
    float hasAlbedo;
    float3 padding;
};

struct PSInput
{
    float4 position : SV_POSITION;
    float3 worldPos : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float2 texcoord : TEXCOORD2;
};

void main(PSInput input)
{
    // Same texture coordinates as GBuffer_PS
    float2 uv = input.texcoord * texelDensity;
    if (worldSpaceUV > 0.5)
    {
        float3 n = abs(normalize(input.normal));
        if (n.y >= n.x && n.y >= n.z)
            uv = input.worldPos.xz * texelDensity;
        else if (n.x >= n.z)
            uv = input.worldPos.zy * texelDensity;
        else
            uv = input.worldPos.xy * texelDensity;
    }
    uv += uvOffset;

    float alpha = materialColor.a;
    if (hasAlbedo > 0.5)
        alpha *= albedoMap.Sample(samplerState, uv).a;
    clip(alpha - DitherThreshold(input.position.xy));
}
