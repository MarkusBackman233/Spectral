// Bloom mip chain (Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare").
// Downsample: 13 taps per output pixel. The first one, from the full resolution image, weights its groups by
// 1 / (1 + luma) so a single very bright pixel (a sun glint) doesn't turn into a flickering blob, and applies the threshold.
// Upsample: 3x3 tent, added onto the next larger mip with additive blending

Texture2D sourceMap : register(t0);
SamplerState clampSampler : register(s3);

cbuffer BloomConstantBuffer : register(b0)
{
    float4 bloomSettings; // x = 0 first downsample / 1 downsample / 2 upsample, y = threshold, z = soft knee, w = upsample radius
    float4 texelSize;     // xy = 1 / source size
};

struct PSInput
{
    float4 Pos : SV_Position;
    float2 tex : TEXCOORD0;
};

float Luma(float3 color)
{
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

float3 Sample(float2 uv)
{
    return sourceMap.SampleLevel(clampSampler, uv, 0).rgb;
}

float KarisWeight(float3 color)
{
    return 1.0 / (1.0 + Luma(color));
}

// Keeps what is brighter than the threshold, with a soft knee so the cut isn't visible
float3 Threshold(float3 color)
{
    const float threshold = bloomSettings.y;
    const float knee = max(threshold * bloomSettings.z, 0.00001);
    const float brightness = max(color.r, max(color.g, color.b));
    float soft = clamp(brightness - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 0.00001);
    const float contribution = max(soft, brightness - threshold) / max(brightness, 0.00001);
    return threshold > 0.0 ? color * contribution : color;
}

float3 Downsample(float2 uv, bool karis)
{
    const float2 t = texelSize.xy;
    const float3 a = Sample(uv + t * float2(-2.0, -2.0));
    const float3 b = Sample(uv + t * float2(0.0, -2.0));
    const float3 c = Sample(uv + t * float2(2.0, -2.0));
    const float3 d = Sample(uv + t * float2(-2.0, 0.0));
    const float3 e = Sample(uv);
    const float3 f = Sample(uv + t * float2(2.0, 0.0));
    const float3 g = Sample(uv + t * float2(-2.0, 2.0));
    const float3 h = Sample(uv + t * float2(0.0, 2.0));
    const float3 i = Sample(uv + t * float2(2.0, 2.0));
    const float3 j = Sample(uv + t * float2(-1.0, -1.0));
    const float3 k = Sample(uv + t * float2(1.0, -1.0));
    const float3 l = Sample(uv + t * float2(-1.0, 1.0));
    const float3 m = Sample(uv + t * float2(1.0, 1.0));

    // Five overlapping 2x2 boxes, the center one counts for half
    const float3 center = (j + k + l + m) * 0.25;
    const float3 topLeft = (a + b + d + e) * 0.25;
    const float3 topRight = (b + c + e + f) * 0.25;
    const float3 bottomLeft = (d + e + g + h) * 0.25;
    const float3 bottomRight = (e + f + h + i) * 0.25;

    float4 sum = 0.0;
    if (karis)
    {
        sum += float4(center, 1.0) * (0.5 * KarisWeight(center));
        sum += float4(topLeft, 1.0) * (0.125 * KarisWeight(topLeft));
        sum += float4(topRight, 1.0) * (0.125 * KarisWeight(topRight));
        sum += float4(bottomLeft, 1.0) * (0.125 * KarisWeight(bottomLeft));
        sum += float4(bottomRight, 1.0) * (0.125 * KarisWeight(bottomRight));
        return sum.rgb / sum.a;
    }
    return center * 0.5 + (topLeft + topRight + bottomLeft + bottomRight) * 0.125;
}

float3 Upsample(float2 uv)
{
    const float2 t = texelSize.xy * bloomSettings.w;
    return (Sample(uv) * 4.0
        + (Sample(uv + t * float2(0.0, -1.0)) + Sample(uv + t * float2(-1.0, 0.0)) + Sample(uv + t * float2(1.0, 0.0)) + Sample(uv + t * float2(0.0, 1.0))) * 2.0
        + Sample(uv + t * float2(-1.0, -1.0)) + Sample(uv + t * float2(1.0, -1.0)) + Sample(uv + t * float2(-1.0, 1.0)) + Sample(uv + t * float2(1.0, 1.0))) / 16.0;
}

float4 main(PSInput input) : SV_TARGET
{
    float3 color;
    if (bloomSettings.x < 0.5)
    {
        color = Threshold(Downsample(input.tex, true));
    }
    else if (bloomSettings.x < 1.5)
    {
        color = Downsample(input.tex, false);
    }
    else
    {
        color = Upsample(input.tex);
    }
    // R11G11B10 can't hold negatives or NaN, keep garbage from spreading over the whole chain
    return float4(max(color, 0.0), 1.0);
}
