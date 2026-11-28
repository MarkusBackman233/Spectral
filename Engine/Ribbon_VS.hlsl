#include "Particle.hlsli"

// Ribbons and trails (the effect's Ribbon Renderer): six vertices per segment between two particles in ribbon order.
// Padding holds the particle's ribbon id, a segment between two ribbons collapses to nothing. Frame holds u.
StructuredBuffer<GpuParticle> Particles : register(t20);

static const float2 Corners[6] = { float2(0, -1), float2(0, 1), float2(1, 1), float2(0, -1), float2(1, 1), float2(1, -1) };

float3 Tangent(uint index, uint first, uint last)
{
    // Through the neighbours of the same ribbon, so joints don't crack
    const GpuParticle p = Particles[index];
    const uint id = asuint(p.Padding);
    float3 before = p.Position;
    float3 after = p.Position;
    if (index > first && asuint(Particles[index - 1].Padding) == id)
        before = Particles[index - 1].Position;
    if (index < last && asuint(Particles[index + 1].Padding) == id)
        after = Particles[index + 1].Position;
    const float3 d = after - before;
    return dot(d, d) > 1e-12 ? normalize(d) : float3(0.0, 1.0, 0.0);
}

ParticlePSInput main(uint vertexId : SV_VertexID)
{
    const uint first = (uint) ParticleSettings.x;
    const uint segment = vertexId / 6;
    const float2 corner = Corners[vertexId % 6];
    const uint a = first + segment;
    const uint b = a + 1;
    const GpuParticle pa = Particles[a];
    const GpuParticle pb = Particles[b];
    const uint index = corner.x > 0.5 ? b : a;
    const GpuParticle p = Particles[index];

    ParticlePSInput output;
    // Settings.y is the batch's last particle: past it are other batches' particles (sprites with id 0 too)
    const float3 tangent = Tangent(index, first, (uint) ParticleSettings.y);
    const float3 toCamera = normalize(ParticleCamera.xyz - p.Position);
    float3 side = cross(tangent, toCamera);
    side = dot(side, side) > 1e-10 ? normalize(side) : ParticleRight.xyz;
    // At least Min Pixel Width on screen, fainter by as much as it was widened. Thinner than a pixel the strip only lit
    // the pixels whose centers it covered, and a tracer seen along its length broke into dashes stacked on each other
    float width = p.Size;
    float4 color = p.Color;
    if (ParticleSettings4.y > 0.0)
    {
        const float depth = max(mul(float4(p.Position, 1.0), ParticleViewProjection).w, 1e-4);
        const float minWidth = ParticleSettings4.y * ParticleSettings4.x * depth;
        if (width < minWidth)
        {
            color.a *= width / minWidth;
            width = minWidth;
        }
    }
    float3 position = p.Position + side * (corner.y * width * 0.5);
    if (asuint(pa.Padding) != asuint(pb.Padding))
    {
        position = pa.Position;
    }
    output.position = mul(float4(position, 1.0), ParticleViewProjection);
    output.worldPos = position;
    output.uv = float2(p.Frame, corner.y * 0.5 + 0.5);
    output.uvNext = float3(output.uv, 0.0);
    output.color = color;
    output.dynamic = p.Dynamic;
    output.ageRandom = float2(p.Age, p.Random);
    output.quadUV = output.uv;
    output.normal = toCamera;
    output.light = 1.0;    // ribbons are lit per pixel
    output.lightAdd = 0.0;
    return output;
}
