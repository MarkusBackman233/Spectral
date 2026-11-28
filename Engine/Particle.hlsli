#ifndef PARTICLE_HLSLI
#define PARTICLE_HLSLI

// Shared by Particle_VS and Particle_PS, must match ParticleRenderer.cpp. The registers are high ones so the
// transparent pass's materials keep theirs (b0-b3, t0-t19, t32+, s0-s8)
struct GpuParticle
{
    float3 Position; // world space center
    float Size;      // width in meters
    float4 Color;    // linear rgb (intensity applied), alpha
    float3 Axis;     // world space velocity, for velocity alignment
    float Rotation;  // radians
    float Frame;     // sprite sheet frame
    float Stretch;   // extra length along Axis in meters (velocity alignment)
    float Length;    // along the card's up side, 0 = Size
    float Padding;   // ribbons: the ribbon's id (asuint)
    float4 Dynamic;  // Dynamic Parameters module, for particle shaders
    float Age;       // 0 at birth, 1 at death
    float Random;    // per particle, 0..1
    float2 Padding2;
};

cbuffer ParticleConstants : register(b6)
{
    matrix ParticleViewProjection;
    float4 ParticleCamera;   // xyz position
    float4 ParticleRight;    // camera right
    float4 ParticleUp;       // camera up
    float4 ParticleSheet;    // columns, rows, frame count, has texture
    float4 ParticleSettings; // first particle, alignment (0 camera, 1 velocity, 2 horizontal; ribbons: last particle), soft distance, lit (1 per pixel, 2 per vertex)
    float4 ParticleSettings2; // additive, light through share, normal roundness (0 flat card, 0.6 ball), texture curve (x 2.2)
    float4 ParticleSettings3; // opaque: alpha cutoff, roughness; time (seconds, particle shaders), blend flip book frames
    float4 ParticleSettings4; // ribbons: meters per pixel at 1 m view depth, min pixel width (0 = off); shape without a texture (ParticleShapeAlpha)
};

struct ParticlePSInput
{
    float4 position : SV_Position;
    float3 worldPos : TEXCOORD0;
    float2 uv : TEXCOORD1;
    float4 color : TEXCOORD2;
    float3 normal : TEXCOORD3;
    float3 uvNext : TEXCOORD4; // the next flip book frame and how far towards it (frame blending)
    float4 dynamic : TEXCOORD5;  // Dynamic Parameters
    float2 ageRandom : TEXCOORD6; // relative age, random
    float2 quadUV : TEXCOORD7;   // 0..1 over the card (the flip book's uv is uv)
    // Lit per vertex (ParticleSettings.w = 2): color = albedo * light + lightAdd (fog), see Particle_VS
    float3 light : TEXCOORD8;
    float3 lightAdd : TEXCOORD9;
};

// The card's coverage without a texture, ParticleSettings4.z: 0 soft circle, 1 square, 2 soft left / right (fades
// towards the left and right edges only; a ribbon's ends), 3 soft top / bottom (towards the top and bottom only; a
// ribbon's edges).
// Returns the falloff before the soft curve: 1 in the middle, 0 at the faded edges
float ParticleShapeFalloff(ParticlePSInput input)
{
    const float2 d = frac(input.uv * max(ParticleSheet.xy, 1.0)) * 2.0 - 1.0;
    const int shape = (int) (ParticleSettings4.z + 0.5);
    const float distance2 = shape == 1 ? 0.0 : shape == 2 ? d.x * d.x : shape == 3 ? d.y * d.y : dot(d, d);
    return saturate(1.0 - distance2);
}

// A flip book sample, blended with the next frame when the system asks for it
float4 ParticleSampleSheet(Texture2D tex, SamplerState state, ParticlePSInput input)
{
    const float4 texel = tex.Sample(state, input.uv);
    if (ParticleSettings3.w > 0.5 && input.uvNext.z > 0.001)
        return lerp(texel, tex.Sample(state, input.uvNext.xy), input.uvNext.z);
    return texel;
}

#ifdef PARTICLE_OPAQUE
// Opaque (alpha cut) systems: G-buffer and shadow pixel shaders. Include common.hlsli first (DitherThreshold)
Texture2D ParticleTexture : register(t30);
SamplerState ParticleSampler : register(s10);

// The texture's alpha is cut at the cutoff, the color's alpha (fade in / out over the lifetime) is dithered.
// Returns the texel as stored (gamma, like the standard material's albedo)
float4 ParticleOpaqueTexel(ParticlePSInput input)
{
    float4 texel;
    if (ParticleSheet.w > 0.5)
    {
        texel = ParticleSampleSheet(ParticleTexture, ParticleSampler, input);
    }
    else
    {
        // No texture: the renderer's shape (a disc, a square, a band)
        texel = float4(1.0, 1.0, 1.0, ParticleShapeFalloff(input));
    }
    clip(texel.a - ParticleSettings3.x);
    clip(saturate(input.color.a) - DitherThreshold(input.position.xy));
    return texel;
}
#endif

#endif
