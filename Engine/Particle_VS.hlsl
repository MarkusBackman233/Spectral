#define LIGHTING_FORWARD
#include "Lighting.hlsli"
#include "Particle.hlsli"

// Six vertices per particle, no vertex buffer: the particle is SV_VertexID / 6 from ParticleSettings.x on
StructuredBuffer<GpuParticle> Particles : register(t20);

static const float2 Corners[6] = { float2(-1, -1), float2(-1, 1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(1, -1) };

ParticlePSInput main(uint vertexId : SV_VertexID)
{
    const GpuParticle p = Particles[(uint) ParticleSettings.x + vertexId / 6];
    const float2 corner = Corners[vertexId % 6];
    const float half = p.Size * 0.5;
    // Length along the card's up side (the velocity with velocity facing)
    const float halfLength = p.Length > 0.0 ? p.Length * 0.5 : half;
    const float s = sin(p.Rotation);
    const float c = cos(p.Rotation);
    const float3 toCamera = normalize(ParticleCamera.xyz - p.Position);

    float3 right;
    float3 up;
    float3 normal;
    float3 position;
    const int alignment = (int) ParticleSettings.y;
    if (alignment == 1)
    {
        // Long side along the velocity, short side facing the camera as far as it can. Half the stretch on each side
        const float speed = length(p.Axis);
        up = speed > 1e-5 ? p.Axis / speed : ParticleUp.xyz;
        right = cross(up, toCamera);
        right = dot(right, right) > 1e-8 ? normalize(right) : ParticleRight.xyz;
        normal = normalize(cross(right, up));
        if (dot(normal, toCamera) < 0.0)
            normal = -normal;
        position = p.Position + right * (corner.x * half) + up * (corner.y * (halfLength + p.Stretch * 0.5));
    }
    else if (alignment == 2)
    {
        // Flat on the ground (ripples, ground dust), rotated about the world up
        right = float3(c, 0.0, s);
        up = float3(-s, 0.0, c);
        normal = float3(0.0, 1.0, 0.0);
        position = p.Position + right * (corner.x * half) + up * (corner.y * halfLength);
    }
    else if (alignment == 3)
    {
        // Tumbling in 3D (leaves, paper, debris): Axis is the particle's own spin axis and Rotation the angle about it.
        // The card's right side turns around the axis and its up side leans 45 degrees off it, so the card wobbles
        // and shows its face and its edge in turn instead of spinning like a revolving door
        const float3 axis = normalize(p.Axis);
        const float3 helper = abs(axis.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        const float3 t = normalize(cross(axis, helper));
        const float3 b = cross(axis, t);
        right = t * c + b * s;
        up = normalize(axis + (b * c - t * s));
        normal = normalize(cross(right, up));
        if (dot(normal, toCamera) < 0.0)
            normal = -normal;
        position = p.Position + right * (corner.x * half) + up * (corner.y * halfLength);
    }
    else if (alignment == 4)
    {
        // Facing the camera's position (big cards near the camera don't swing when it turns), upright
        const float3 worldUp = abs(toCamera.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(0.0, 0.0, 1.0);
        const float3 baseRight = normalize(cross(worldUp, toCamera));
        const float3 baseUp = cross(toCamera, baseRight);
        right = baseRight * c + baseUp * s;
        up = baseUp * c - baseRight * s;
        normal = toCamera;
        position = p.Position + right * (corner.x * half) + up * (corner.y * halfLength);
    }
    else
    {
        // In the camera's plane, so neighbouring particles don't turn against each other at the screen's edges
        right = ParticleRight.xyz * c + ParticleUp.xyz * s;
        up = ParticleUp.xyz * c - ParticleRight.xyz * s;
        normal = toCamera;
        position = p.Position + right * (corner.x * half) + up * (corner.y * halfLength);
    }

    ParticlePSInput output;
    output.position = mul(float4(position, 1.0), ParticleViewProjection);
    output.worldPos = position;
    // A ball's normals rather than a flat card's, lit smoke gets a round light side and a dark side. Opaque systems
    // (roundness 0) keep the card's own normal
    const float roundness = (alignment == 2 || alignment == 3) ? 0.0 : ParticleSettings2.z;
    output.normal = normalize(normal + (right * corner.x + up * corner.y) * roundness);

    float2 uv = float2(corner.x * 0.5 + 0.5, 0.5 - corner.y * 0.5);
    const float columns = max(ParticleSheet.x, 1.0);
    const float rows = max(ParticleSheet.y, 1.0);
    const float frames = max(ParticleSheet.z, 1.0);
    const float frame = fmod(floor(max(p.Frame, 0.0)), frames);
    const float column = fmod(frame, columns);
    const float row = floor(frame / columns);
    output.uv = (uv + float2(column, row)) / float2(columns, rows);
    const float next = fmod(frame + 1.0, frames);
    output.uvNext = float3((uv + float2(fmod(next, columns), floor(next / columns))) / float2(columns, rows), frac(max(p.Frame, 0.0)));
    output.color = p.Color;
    output.dynamic = p.Dynamic;
    output.ageRandom = float2(p.Age, p.Random);
    output.quadUV = uv;

    // Lit transparent cards are lit here, at their corners, and the light is interpolated over the card (Unreal lights
    // translucent particles per vertex too). Lit per pixel, every layer of smoke ran the whole light model (sun
    // cascades, shadowed point lights, probes, GI volume) on every pixel it covered: with the camera inside a big fire
    // that was 3 of its 3.8 ms. Diffuse is albedo * light + fog, so two evaluations separate the two. Every corner is
    // lit at the particle's center with its own (rounded) normal: the corners of a big card reach out of a fire's
    // point lights, and interpolating them lost the bright middle
    output.light = 1.0;
    output.lightAdd = 0.0;
    [branch]
    if (ParticleSettings.w > 1.5)
    {
        const LitColor white = ShadeSurface(p.Position, output.normal, 1.0, 1.0, ParticleSettings2.y, 1.0, 1.0, 0.0, true);
        const LitColor black = ShadeSurface(p.Position, output.normal, 0.0, 1.0, ParticleSettings2.y, 1.0, 1.0, 0.0, true);
        output.light = white.Diffuse - black.Diffuse;
        output.lightAdd = black.Diffuse;
    }
    return output;
}
