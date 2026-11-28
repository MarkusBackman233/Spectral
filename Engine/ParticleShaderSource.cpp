#include "Shader.h"

// "SpectralParticle.hlsli", served to project shaders by Shader's include handler. A particle shader:
//
//     #include "SpectralParticle.hlsli"
//     Texture2D Flames;
//     cbuffer Material : register(b2) { float Glow = 4.0; }
//     ParticleSurface ParticleMain(ParticleInput p)
//     {
//         ParticleSurface s = DefaultParticleSurface(p);
//         float4 t = SampleSheet(Flames, p);
//         s.Color = Linear(t.rgb) * p.Color.rgb * Glow;
//         s.Opacity = t.a * p.Color.a;
//         return s;
//     }
//
// The header's PSMain wraps ParticleMain for the pass it is compiled for (SPECTRAL_PARTICLE_TRANSPARENT,
// SPECTRAL_PARTICLE_GBUFFER, SPECTRAL_SHADOW; SPECTRAL_PARTICLE_REFLECT only for reading the textures and
// parameters). User guide: Docs/Particles.md, "Particle shaders"
const char* Shader::ParticleHeader()
{
    static const char* const source = R"HLSL(
#ifndef SPECTRAL_PARTICLE_HLSLI
#define SPECTRAL_PARTICLE_HLSLI
#if defined(SPECTRAL_PARTICLE_REFLECT) || defined(SPECTRAL_PARTICLE_GBUFFER) || defined(SPECTRAL_SHADOW)
#include "common.hlsli"
#else
#define LIGHTING_FORWARD
#include "Lighting.hlsli"
#endif
#include "Particle.hlsli"

SamplerState ParticleSampler : register(s10);

// What a particle shader gets for a pixel
struct ParticleInput
{
    float3 WorldPosition;
    float2 UV;          // the flip book frame's uv (the renderer's Columns / Rows)
    float2 UVNext;      // the next frame's
    float FrameBlend;   // 0..1 towards the next frame
    float2 QuadUV;      // 0..1 over the card (ribbons: along, across)
    float4 Color;       // the particle's color (linear, above 1 glows), alpha
    float3 Normal;      // facing the camera
    float4 Dynamic;     // the Dynamic Parameters module
    float Age;          // 0 at birth, 1 at death
    float Random;       // 0..1 per particle
    float2 Pixel;       // screen pixel
    float Time;         // seconds
};

struct ParticleSurface
{
    float3 Color;       // linear light (unlit) or albedo (Lit / Opaque)
    float Opacity;
    float3 Normal;
    float Roughness;    // Opaque
    float3 Emission;    // light added after the lighting (transparent passes)
};

ParticleSurface DefaultParticleSurface(ParticleInput p)
{
    ParticleSurface s;
    s.Color = p.Color.rgb;
    s.Opacity = p.Color.a;
    s.Normal = p.Normal;
    s.Roughness = 0.8;
    s.Emission = 0.0;
    return s;
}

// 8 bit textures store gamma encoded color
float3 Linear(float3 c) { return pow(saturate(c), 2.2); }

// A flip book texture at the particle's frame, cross faded into the next one when the renderer blends frames
float4 SampleSheet(Texture2D tex, ParticleInput p)
{
    const float4 a = tex.Sample(ParticleSampler, p.UV);
    const float4 b = tex.Sample(ParticleSampler, p.UVNext);
    return lerp(a, b, ParticleSettings3.w > 0.5 ? p.FrameBlend : 0.0);
}

float4 SampleQuad(Texture2D tex, ParticleInput p, float2 uv) { return tex.Sample(ParticleSampler, uv); }

#if !defined(SPECTRAL_PARTICLE_REFLECT) && !defined(SPECTRAL_PARTICLE_GBUFFER) && !defined(SPECTRAL_SHADOW)
#define SPECTRAL_PARTICLE_FORWARD
// The view's size in pixels
float2 ScreenSize()
{
    uint width, height;
    sceneDepthMap.GetDimensions(width, height);
    return float2(width, height);
}
// The lit scene behind the particle (refraction, heat haze), linear HDR. Particles drawn earlier in the transparent
// pass aren't in it
float3 SceneBehind(float2 pixel) { return SceneColorAt(clamp(pixel, 0.0, ScreenSize() - 1.0)); }
#else
float2 ScreenSize() { return float2(1920.0, 1080.0); }
float3 SceneBehind(float2 pixel) { return 0.0; }
#endif

// ---- Helpers with the meaning of Unreal's material nodes (Tools/UnrealImport/material_hlsl.py writes them)
float4 SafeDivisor(float4 b) { return (abs(b) < 1e-6) ? (b < 0.0 ? -1e-6 : 1e-6) : b; }
// 8 bit color textures store gamma encoded color
float4 LinearTexel(float4 t) { return float4(pow(saturate(t.rgb), 2.2), t.a); }
// A normal map texel to a -1..1 tangent space normal, z rebuilt (Unreal's normal map compression keeps x, y)
float4 DecodeNormalMap(float4 t)
{
    const float2 xy = t.xy * 2.0 - 1.0;
    return float4(xy, sqrt(saturate(1.0 - dot(xy, xy))), 1.0);
}
// SphereMask: 1 inside, falling off towards the radius, hardness in percent
float SphereMask(float2 a, float2 b, float radius, float hardnessPercent)
{
    const float d = length(a - b) / max(radius, 1e-5);
    return saturate((1.0 - d) / max(1.0 - hardnessPercent * 0.01, 1e-5));
}
// SphereGradient-2D: a sphere's height over a disc, 0..1
float SphereGradient2D(float2 uv, float2 center, float radius)
{
    const float d = saturate(length(uv - center) / max(radius, 1e-5));
    return sqrt(saturate(1.0 - d * d));
}
// RadialGradientExponential: 1 in the middle, exponential falloff to the radius
float RadialGradientExponential(float2 uv, float2 center, float radius, float density, bool invert)
{
    const float g = pow(saturate(1.0 - length(uv - center) / max(radius, 1e-5)), max(density, 1e-3));
    return invert ? 1.0 - g : g;
}
// CustomRotator: uv turned about center by angle (0..1 = a full turn)
float2 RotateUV(float2 uv, float2 center, float angle)
{
    float s, c;
    sincos(angle * 6.283185307, s, c);
    const float2 d = uv - center;
    return center + float2(d.x * c - d.y * s, d.x * s + d.y * c);
}

// 0 where the card touches the opaque scene, 1 from `distance` meters in front of it (Unreal's DepthFade)
#ifdef SPECTRAL_PARTICLE_FORWARD
float DepthFadeFactor(ParticleInput p, float distance)
{
    float3 behind;
    if (distance <= 0.0 || !SceneWorldPositionAt(p.Pixel, behind))
        return 1.0;
    return saturate((length(behind - ParticleCamera.xyz) - length(p.WorldPosition - ParticleCamera.xyz)) / distance);
}
#else
float DepthFadeFactor(ParticleInput p, float distance) { return 1.0; }
#endif

// Fresnel: 1 where the card is seen edge on
float FresnelFactor(ParticleInput p, float exponent, float baseReflectFraction)
{
    const float facing = saturate(abs(dot(normalize(p.Normal), normalize(ParticleCamera.xyz - p.WorldPosition))));
    return pow(1.0 - facing, max(exponent, 1e-3)) * (1.0 - baseReflectFraction) + baseReflectFraction;
}

// Unreal's Refraction (index of refraction): the scene behind, moved along the tangent space normal. Shows the moved
// scene where it moves, the surface's own color by its opacity
ParticleSurface Refract(ParticleInput p, ParticleSurface s, float3 normal, float indexOfRefraction)
{
    const float2 offset = float2(normal.x, -normal.y) * (indexOfRefraction - 1.0) * 0.1 * ScreenSize().y;
    const float3 behind = SceneBehind(p.Pixel + offset);
    const float own = saturate(s.Opacity);
    s.Color = lerp(behind, s.Color + s.Emission, own);
    s.Emission = 0.0;
    s.Opacity = max(own, saturate(length(offset) * 0.5));
    return s;
}

ParticleSurface ParticleMain(ParticleInput p);

ParticleInput SpectralParticleInput(ParticlePSInput input)
{
    ParticleInput p;
    p.WorldPosition = input.worldPos;
    p.UV = input.uv;
    p.UVNext = input.uvNext.xy;
    p.FrameBlend = input.uvNext.z;
    p.QuadUV = input.quadUV;
    p.Color = input.color;
    p.Normal = normalize(input.normal);
    p.Dynamic = input.dynamic;
    p.Age = input.ageRandom.x;
    p.Random = input.ageRandom.y;
    p.Pixel = input.position.xy;
    p.Time = ParticleSettings3.z;
    return p;
}

#if defined(SPECTRAL_PARTICLE_GBUFFER)
uint4 PSMain(ParticlePSInput input) : SV_Target
{
    ParticleSurface s = ParticleMain(SpectralParticleInput(input));
    clip(s.Opacity - ParticleSettings3.x);
    const float translucency = saturate(ParticleSettings2.y);
    return CreateGBuffer(normalize(s.Normal), pow(saturate(s.Color), 1.0 / 2.2), saturate(s.Roughness), translucency, 1.0, translucency > 0.0 ? 1 : 0);
}
#elif defined(SPECTRAL_SHADOW)
void PSMain(ParticlePSInput input)
{
    ParticleSurface s = ParticleMain(SpectralParticleInput(input));
    clip(s.Opacity - ParticleSettings3.x);
}
#elif defined(SPECTRAL_PARTICLE_REFLECT)
float4 PSMain(ParticlePSInput input) : SV_Target
{
    ParticleSurface s = ParticleMain(SpectralParticleInput(input));
    return float4(s.Color + s.Emission, s.Opacity);
}
#else
// Premultiplied like the engine's particles: rgb = color * alpha, additive batches return alpha 0
float4 PSMain(ParticlePSInput input) : SV_Target
{
    ParticleInput p = SpectralParticleInput(input);
    ParticleSurface s = ParticleMain(p);
    float alpha = saturate(s.Opacity);
    const float softDistance = ParticleSettings.z;
    if (softDistance > 0.0)
    {
        float3 behind;
        if (SceneWorldPositionAt(input.position.xy, behind))
        {
            const float gap = distance(ParticleCamera.xyz, behind) - distance(ParticleCamera.xyz, input.worldPos);
            alpha *= saturate(gap / softDistance);
        }
    }
    clip(alpha - 0.002);
    float3 color = s.Color;
    if (ParticleSettings.w > 0.5)
    {
        const LitColor lit = ShadeSurface(input.worldPos, normalize(s.Normal), s.Color, 1.0, ParticleSettings2.y, 1.0, 1.0, 0.0, true);
        color = lit.Diffuse;
    }
    color += s.Emission;
    return float4(color * alpha, ParticleSettings2.x > 0.5 ? 0.0 : alpha);
}
#endif
#endif
)HLSL";
    return source;
}
