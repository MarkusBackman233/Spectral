#include "ssr.hlsli"

// Turns the noisy one ray per pixel trace into stable reflections:
// a depth aware 3x3 average of this frame's trace, blended with last frame's result reprojected to this frame.
// The history is clamped to the color range of the current neighbourhood so moving objects don't leave trails

Texture2D<uint4> gbufferMap : register(t0);
Texture2D depthMap : register(t1);
Texture2D traceMap : register(t2);              // SSR_PS output, premultiplied
Texture2D previousResolvedMap : register(t3);   // this pass's output from last frame

// How much of this frame goes into the result, lower is smoother but slower to react
#define CurrentFrameWeight 0.1
// Width of the allowed history range in standard deviations of the neighbourhood. Tight while the camera moves so
// nothing smears, wide when it stands still: at grazing angles the trace makes bands where all neighbours agree,
// a tight range there pins the history to the current frame and the bands never average out
#define ClampWidthMoving 1.25
#define ClampWidthStill 6.0

float4 main(PSInput input) : SV_TARGET
{
    const int2 pixel = int2(input.Pos.xy);
    const uint4 gbuffer = gbufferMap.Load(int3(pixel, 0));

    float4 result = 0.0;
    [branch]
    // Foliage gets no screen space reflections (SSR_PS skips it), but the history reprojected from the ground
    // behind blades moving in the wind gave the grass a grey reflective sheen
    const bool foliage = (bool) ((gbuffer.w >> 1) & 0x00000001);
    // Rough surfaces aren't traced either (SSR_PS, roughness 0.6 and up), their trace is zero. The 3x3 neighbourhood
    // here ran on all of them anyway (most of an outdoor frame), and only bled smooth neighbours' reflections onto them
    const float roughness = (float) ((gbuffer.x >> 24) & 0x000000FF) / 255.0f;
    if (gbuffer.w != 0 && !foliage && roughness < 0.6)
    {
        const float depth = depthMap.Load(int3(pixel, 0)).r;
        const float viewDepth = LinearDepth(depth);

        // Mean and variance of the trace around the pixel, neighbours on other surfaces are left out
        float4 sum = 0.0;
        float4 sumSquared = 0.0;
        float weight = 0.0;
        [unroll]
        for (int y = -1; y <= 1; y++)
        {
            [unroll]
            for (int x = -1; x <= 1; x++)
            {
                const int3 neighbour = int3(pixel + int2(x, y), 0);
                const float neighbourDepth = LinearDepth(depthMap.Load(neighbour).r);
                const float w = saturate(1.0 - abs(neighbourDepth - viewDepth) / (viewDepth * 0.03 + 0.05)) + 0.0001;
                const float4 value = traceMap.Load(neighbour);
                sum += value * w;
                sumSquared += value * value * w;
                weight += w;
            }
        }
        const float4 mean = sum / weight;
        const float4 deviation = sqrt(max(sumSquared / weight - mean * mean, 0.0));
        result = mean;

        bool onPreviousScreen = false;
        const float2 previousUV = PreviousScreenUV(input.tex, depth, onPreviousScreen);
        if (ssrSettings.w > 0.5 && onPreviousScreen)
        {
            // How far this surface point moved on screen since last frame, in pixels
            const float motion = length((previousUV - input.tex) * depthParameters.zw);
            const float clampWidth = lerp(ClampWidthStill, ClampWidthMoving, saturate(motion * 2.0));
            float4 history = previousResolvedMap.SampleLevel(clampSampler, previousUV, 0);
            history = clamp(history, mean - deviation * clampWidth, mean + deviation * clampWidth);
            result = lerp(history, mean, CurrentFrameWeight);
        }
    }
    return result;
}
