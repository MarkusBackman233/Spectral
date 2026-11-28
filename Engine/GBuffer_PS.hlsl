#include "StandardMaterial.hlsli"

// The standard material into the G-buffer, the sampling is in StandardMaterial.hlsli (shared with Transparent_PS)
uint4 main(PSInput input) : SV_Target
{
    StandardSurface s = SampleStandardMaterial(input);

    // Dithered alpha: a screen door pattern keeps a share of the pixels equal to the alpha. Otherwise a cutout
    if (data3.x > 0.5)
        clip(s.Albedo.a - DitherThreshold(input.position.xy));
    else if (s.Albedo.a < 0.1)
        discard;

    return CreateGBuffer(s.Normal, s.Albedo.xyz, s.Roughness, s.Metallic, s.AO, 0);
}
