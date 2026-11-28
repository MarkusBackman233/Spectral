#define LIGHTING_FORWARD
#include "Lighting.hlsli"
#include "Particle.hlsli"

Texture2D ParticleTexture : register(t30);
SamplerState ParticleSampler : register(s10);

// Premultiplied output: rgb = color * alpha. Transparent systems blend with one / inverse source alpha, additive ones
// with one / one (their alpha is ignored)
float4 main(ParticlePSInput input) : SV_Target
{
    float4 texel;
    if (ParticleSheet.w > 0.5)
    {
        texel = ParticleSampleSheet(ParticleTexture, ParticleSampler, input);
        texel.rgb = pow(saturate(texel.rgb), 2.2 * ParticleSettings2.w);
    }
    else
    {
        // No texture: the renderer's shape (a soft round puff by default)
        const float falloff = ParticleShapeFalloff(input);
        texel = float4(1.0, 1.0, 1.0, falloff * sqrt(falloff));
    }
    float alpha = saturate(texel.a * input.color.a);

    // Soft particles: fade where the card cuts into the opaque scene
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

    const float3 albedo = texel.rgb * input.color.rgb;
    float3 color = albedo;
    if (ParticleSettings.w > 1.5)
    {
        // Lit per vertex (Particle_VS)
        color = albedo * input.light + input.lightAdd;
    }
    else if (ParticleSettings.w > 0.5)
    {
        // Lit like foliage: wrapped diffuse and light through the particle (smoke glows with the sun behind it)
        const LitColor lit = ShadeSurface(input.worldPos, normalize(input.normal), albedo, 1.0, ParticleSettings2.y, 1.0, 1.0, 0.0, true);
        color = lit.Diffuse;
    }
    return float4(color * alpha, ParticleSettings2.x > 0.5 ? 0.0 : alpha);
}
