// HDR to display: bloom, exposure, tonemapper (AgX or the old luminance curve), look, encoding.
// Writes perceptual luma to alpha, FXAA runs after this and uses it to find edges

Texture2D hdrMap : register(t0);
Texture2D bloomMap : register(t1); // unbound (bloom off) reads as zero
StructuredBuffer<float> autoExposure : register(t2); // [0] = EV from AutoExposureAdapt_CS
SamplerState clampSampler : register(s3);

cbuffer TonemapConstantBuffer : register(b0)
{
    float4 tonemapSettings; // x = exposure multiplier, y = bloom intensity (added), z = 1 / bloom mip count, w = 0 AgX / 1 legacy
    float4 lookOffset;      // xyz, w = saturation
    float4 lookSlope;       // xyz
    float4 lookPower;       // xyz
    float4 exposureSettings; // x = 1 auto exposure on
};

struct PSInput
{
    float4 Pos : SV_Position;
    float2 tex : TEXCOORD0;
};

// ---- AgX (Troy Sobotka), the polynomial fit by Benjamin Wrensch: https://iolite-engine.com/blog_posts/minimal_agx_implementation
// The matrices are written in GLSL column order, mul(color, matrix) in HLSL gives the same result as matrix * color there

float3 AgxContrast(float3 x)
{
    const float3 x2 = x * x;
    const float3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}

// Linear Rec.709 to the AgX base image (display encoded, about sRGB)
float3 Agx(float3 color)
{
    const float3x3 agxInset = float3x3(
        0.842479062253094, 0.0423282422610123, 0.0423756549057051,
        0.0784335999999992, 0.878468636469772, 0.0784336,
        0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const float minEv = -12.47393;
    const float maxEv = 4.026069;

    color = mul(color, agxInset);
    color = clamp(log2(max(color, 1e-10)), minEv, maxEv);
    color = (color - minEv) / (maxEv - minEv);
    return AgxContrast(color);
}

// Back out of the AgX space, the result is still display encoded
float3 AgxOutset(float3 color)
{
    const float3x3 agxOutset = float3x3(
        1.19687900512017, -0.0528968517574562, -0.0529716355144438,
        -0.0980208811401368, 1.15190312990417, -0.0980434501171241,
        -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    // The reference linearizes with pow 2.2 here and the caller encodes again, the two cancel out
    return mul(color, agxOutset);
}

// ASC CDL in display space
float3 ApplyLook(float3 color)
{
    const float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
    color = pow(max(color * lookSlope.xyz + lookOffset.xyz, 0.0), lookPower.xyz);
    const float lookLuma = dot(color, float3(0.2126, 0.7152, 0.0722));
    return lookLuma + lookOffset.w * (color - lookLuma);
}

// What the engine did before, kept to compare against. Its luminance curve with exposure 1 and white 1,
// L * (1 + L) / (1 + L), is just L, so it was a clamp with gamma: everything above 1 burned out flat
float3 LegacyTonemap(float3 color)
{
    return pow(max(color, 0.0), 1.0 / 2.2);
}

float4 main(PSInput input) : SV_TARGET
{
    float3 color = hdrMap.Load(int3(input.Pos.xy, 0)).rgb;
    // Added on top. Mixing it in (lerp) kept the total light the same but moved it from lit surfaces into the dark
    // around them, so more bloom made the parts you look at darker
    const float3 bloom = bloomMap.SampleLevel(clampSampler, input.tex, 0).rgb * tonemapSettings.z;
    color += bloom * tonemapSettings.y;
    color *= tonemapSettings.x;
    if (exposureSettings.x > 0.5)
    {
        color *= exp2(autoExposure[0]);
    }

    float3 display;
    if (tonemapSettings.w < 0.5)
    {
        display = AgxOutset(ApplyLook(Agx(color)));
    }
    else
    {
        display = ApplyLook(LegacyTonemap(color));
    }
    display = saturate(display);

    const float luma = dot(display, float3(0.299, 0.587, 0.114));
    return float4(display, luma);
}
