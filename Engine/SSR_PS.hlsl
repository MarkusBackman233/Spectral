#include "ssr.hlsli"

// Screen space reflection ray trace. One jittered ray per pixel, SSRResolve_PS averages the noise over frames.
// Output is premultiplied: rgb = reflected color * confidence, a = confidence (0 = no hit, use the environment map)

Texture2D<uint4> gbufferMap : register(t0);
Texture2D depthMap : register(t1);
Texture2D litHistoryMap : register(t2); // last frame's lit image

float InterleavedGradientNoise(float2 pixel)
{
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// No early returns, they make the compiler warn about the loops. main skips the call for pixels that don't reflect
float4 TraceReflection(float3 worldPosition, float3 normal, float roughnessFade, float2 pixel)
{
    const float2 screenSize = depthParameters.zw;
    const float nearClip = depthParameters.y / (1.0 - depthParameters.x);
    const float3 viewDir = normalize(cameraPosition.xyz - worldPosition);
    const float3 direction = normalize(reflect(-viewDir, normal));
    const float viewDistance = length(worldPosition - cameraPosition.xyz);
    const float3 origin = worldPosition + normal * (0.01 + viewDistance * 0.002);

    float rayLength = ssrSettings.y;
    const float4 h0 = mul(float4(origin, 1.0), ViewProjection);
    float4 h1 = mul(float4(origin + direction * rayLength, 1.0), ViewProjection);
    // A ray toward the camera has to end before it crosses the near plane, past it the projection flips
    if (h1.w < nearClip)
    {
        rayLength *= (h0.w - nearClip * 1.01) / max(h0.w - h1.w, 0.0001);
        h1 = mul(float4(origin + direction * rayLength, 1.0), ViewProjection);
    }

    // Stepping evenly in screen space, view depth is interpolated as 1 / w which is linear on screen
    const float k0 = 1.0 / h0.w;
    const float k1 = 1.0 / h1.w;
    const float2 p0 = (h0.xy * k0 * float2(0.5, -0.5) + 0.5) * screenSize;
    const float2 p1 = (h1.xy * k1 * float2(0.5, -0.5) + 0.5) * screenSize;

    // Only the part of the ray on screen can hit anything. A ray toward the camera projects to a huge length on screen,
    // spreading the steps over all of it left a few on the visible part and stepped over most hits, so the probe showed.
    // tEnd is where the ray leaves the screen, the steps cover 0..tEnd (1 / w stays linear in t, nothing else changes)
    const float2 delta = p1 - p0;
    const float2 exitBounds = delta > 0.0 ? (screenSize - 1.0 - p0) : -p0;
    const float2 exitT = abs(delta) > 0.00001 ? exitBounds / delta : 1.0;
    const float tEnd = saturate(min(exitT.x, exitT.y));
    const float stepCount = clamp(length(delta) * tEnd / 4.0, 8.0, 64.0);
    // Different start offset per pixel and per frame, the resolve averages them into a smooth result
    const float jitter = InterleavedGradientNoise(pixel + 5.588238 * fmod(frameData.x, 64.0));

    // A hit is where the ray goes from in front of the depth buffer to behind it. Steps on steep rays move further in
    // depth than the thickness, so the crossing is found with a binary search first and the thickness is checked there.
    // Testing the thickness at the steps themselves skipped most crossings and left reflections as a sparse dot grid
    float previousT = 0.0;
    // The ray can start behind its own surface (a steep surface covers few depth samples), only a crossing counts
    bool wasInFront = false;
    float hitT = -1.0;
    for (float i = 0.0; i < stepCount; i += 1.0)
    {
        const float t = (i + jitter) / stepCount * tEnd;
        const float2 p = lerp(p0, p1, t);
        if (any(p < 0.0) || any(p >= screenSize))
        {
            break;
        }
        const float rayDepth = 1.0 / lerp(k0, k1, t);
        const bool behind = rayDepth > LinearDepth(depthMap.Load(int3(p, 0)).r);
        if (behind && wasInFront)
        {
            float low = previousT;
            float high = t;
            [unroll]
            for (int j = 0; j < 6; j++)
            {
                const float middle = (low + high) * 0.5;
                const float middleRayDepth = 1.0 / lerp(k0, k1, middle);
                if (middleRayDepth > LinearDepth(depthMap.Load(int3(lerp(p0, p1, middle), 0)).r))
                {
                    high = middle;
                }
                else
                {
                    low = middle;
                }
            }

            const float2 crossing = lerp(p0, p1, high);
            const float crossingRayDepth = 1.0 / lerp(k0, k1, high);
            const float crossingSceneDepth = LinearDepth(depthMap.Load(int3(crossing, 0)).r);
            // Behind the visible surface, but not so far that the ray passed behind the object
            const float thickness = ssrSettings.z + crossingRayDepth * 0.01;
            // Only surfaces facing the ray count, the back of a thin object is passed by
            const uint4 candidate = gbufferMap.Load(int3(crossing, 0));
            if (crossingRayDepth - crossingSceneDepth < thickness && candidate.w != 0 && dot(DecodeGBufferNormal(candidate), direction) <= 0.1)
            {
                hitT = high;
                break;
            }
        }
        wasInFront = !behind;
        previousT = t;
    }

    const bool hit = hitT >= 0.0;
    const float high = max(hitT, 0.0);
    const float2 hitPixel = lerp(p0, p1, high);
    // Checked in the loop already
    const bool frontFace = true;

    // The lit image is from last frame, look the hit point up where it was then
    const float2 hitUV = (floor(hitPixel) + 0.5) / screenSize;
    bool onPreviousScreen;
    const float2 previousUV = PreviousScreenUV(hitUV, depthMap.Load(int3(hitPixel, 0)).r, onPreviousScreen);

    // Fade near the screen edges and the end of the ray instead of cutting off
    const float2 edge = min(hitUV, 1.0 - hitUV);
    const float edgeFade = saturate(min(edge.x, edge.y) / 0.08);
    // By the real distance to the hit against SSR Max Distance. Fading by the screen space position along the ray faded
    // close hits of rays toward the camera, which are cut short at the near plane. t is linear on screen, the matching
    // fraction of the 3D ray is t * k1 / lerp(k0, k1, t)
    const float hitDistance = high * k1 / max(lerp(k0, k1, high), 1e-8) * rayLength;
    const float distanceFade = 1.0 - smoothstep(ssrSettings.y * 0.7, ssrSettings.y, hitDistance);

    const float3 color = litHistoryMap.SampleLevel(clampSampler, previousUV, 0).rgb;
    const float confidence = saturate(ssrSettings.x) * roughnessFade * edgeFade * distanceFade;
    return hit && frontFace && onPreviousScreen ? float4(color * confidence, confidence) : 0.0;
}

float4 main(PSInput input) : SV_TARGET
{
    const int2 pixel = int2(input.Pos.xy);
    const uint4 gbuffer = gbufferMap.Load(int3(pixel, 0));
    const float roughness = (float) ((gbuffer.x >> 24) & 0x000000FF) / 255.0f;
    const bool foliage = (bool) ((gbuffer.w >> 1) & 0x00000001);
    // Rough surfaces would need a blurred reflection, they keep the prefiltered environment map
    // A hit is used at full strength up to roughness 0.4, the probe or sky behind it only fills in where the ray misses.
    // Fading from 0 meant a surface at roughness 0.3 showed half probe even where the real reflection was found
    const float roughnessFade = 1.0 - smoothstep(0.4, 0.6, roughness);

    float4 result = 0.0;
    [branch]
    if (gbuffer.w != 0 && !foliage && roughnessFade > 0.0)
    {
        const float depth = depthMap.Load(int3(pixel, 0)).r;
        const float3 worldPosition = ReconstructWorldPosition(input.tex, depth);
        result = TraceReflection(worldPosition, DecodeGBufferNormal(gbuffer), roughnessFade, input.Pos.xy);
    }
    return result;
}
