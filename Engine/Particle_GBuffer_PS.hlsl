#include "common.hlsli"
#define PARTICLE_OPAQUE
#include "Particle.hlsli"

// Opaque particle systems (leaves, debris) into the G-buffer, lit by the deferred pass like any mesh.
// Translucency above 0 marks the pixel as foliage (wrapped light, light through the card), stored in the metallic channel
uint4 main(ParticlePSInput input) : SV_Target
{
    const float4 texel = ParticleOpaqueTexel(input);
    // The particle color is linear (intensity applied), the G-buffer's albedo is stored like a texture
    const float3 tint = pow(saturate(input.color.rgb), 1.0 / 2.2);
    const float translucency = saturate(ParticleSettings2.y);
    return CreateGBuffer(normalize(input.normal), saturate(texel.rgb * tint), saturate(ParticleSettings3.y), translucency, 1.0, translucency > 0.0 ? 1 : 0);
}
