#define LIGHTING_FORWARD
#include "Lighting.hlsli"
#include "StandardMaterial.hlsli"

// The standard material on transparent and additive surfaces: lit like the G-buffer's pixels (ShadeSurface), drawn
// after them with blending. Premultiplied: reflections stay at full strength however clear the surface is, glass
// keeps its reflections. Blend state: one / inverse source alpha (transparent) or one / one (additive)
float4 main(PSInput input, bool frontFace : SV_IsFrontFace) : SV_Target
{
    StandardSurface s = SampleStandardMaterial(input);
    // Two sided materials show their back faces, lit from that side
    float3 normal = frontFace ? s.Normal : -s.Normal;
    const float alpha = saturate(s.Albedo.a);
    LitColor lit = ShadeSurface(input.worldPos, normal, pow(saturate(s.Albedo.rgb), 2.2), s.Roughness, 1.0 - s.Metallic, s.AO, 1.0, 0.0, false);
    return float4(lit.Diffuse * alpha + lit.Specular, alpha);
}
