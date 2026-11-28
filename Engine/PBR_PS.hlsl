#include "Lighting.hlsli"

// Lights every G-buffer pixel, the lighting itself is ShadeSurface in Lighting.hlsli
float4 main(VVSOutput input) : SV_TARGET
{
    uint4 gbuffer = gbufferMap.Load(int3(input.Pos.xy, 0));
    clip(((float) gbuffer.w) - 0.1);

    float encodedX = float(gbuffer.x & 0x0FFFFFF) / 16777215.0;
    float encodedY = float(gbuffer.y & 0x0FFFFFF) / 16777215.0;
    float2 encoded = float2(encodedX, encodedY);

    float3 normal = Decode(encoded);

    float3 albedo;
    albedo.x = (float) (gbuffer.z & 0x000000FF) / 255.0f;
    albedo.y = (float) ((gbuffer.z >> 8) & 0x000000FF) / 255.0f;
    albedo.z = (float) ((gbuffer.z >> 16) & 0x000000FF) / 255.0f;
    albedo = pow(albedo, 2.2);
    float roughness =   (float) ((gbuffer.x >> 24) & 0x000000FF) / 255.0f;
    float metallic = 1.0 - (float) ((gbuffer.y >> 24) & 0x000000FF) / 255.0f;
    float ao =          (float) ((gbuffer.z >> 24) & 0x000000FF) / 255.0f;

    float depth = depthMap.Load(int3(input.Pos.xy, 0)).r;

    bool foliage = (bool) ((gbuffer.w >> 1) & 0x00000001);

    float3 worldPosition = ReconstructWorldPosition(input.texcoord, depth);
    // A probe capture is drawn in a corner of the frame, the SSAO buffer holds the frame's own occlusion
    const bool capturingProbe = probeSettings.z > 0.5;
    float ssao = capturingProbe ? 1.0 : BlurredSSAO(int2(input.Pos.xy), LinearDepth(depth));
    // Unbound (reflections off) reads as zero, which leaves the environment map
    const float4 reflection = reflectionMap.Load(int3(input.Pos.xy, 0));

    LitColor lit = ShadeSurface(worldPosition, normal, albedo, roughness, metallic, ao, ssao, reflection, foliage);
    float3 finalColor = lit.Diffuse + lit.Specular;
    const float luminance = dot(finalColor, float3(0.2126, 0.7152, 0.0722));
    return float4(finalColor, luminance);
}
