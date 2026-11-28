// Baking the probes of a GI volume (IrradianceVolumeManager): turns the rays IrradianceTrace_CS traced from a probe
// into what the PBR pass reads. One thread group per probe of the job, the rays have equal solid angles
//  - ambient cube of the probe (6 texels of its irradiance row) and its offset (7th texel)
//  - 16x16 octahedral mean distance and mean squared distance, for the visibility test in PBR_PS. Stored as 16 bit
//    UNORM divided by the probe's max distance (and its square): half floats lost the variance to cancellation
// Texel layouts are in IrradianceVolume.hlsli, 256 probes per row
//  - in relocation passes only: what the probe sees for IrradianceVolumeManager::MoveProbes
#include "common.hlsli"

struct JobProbe
{
    float4 Position;    // xyz = world position, w = probe index
    float4 Offset;      // xyz = moved out of geometry by, w = level + 1, 0 if unused
    float4 Data;        // x = longest distance the distance map holds
};

StructuredBuffer<float4> rays : register(t0);           // rgb = light, a = distance, negative for a back face
StructuredBuffer<float4> rayDirections : register(t1);
StructuredBuffer<JobProbe> probes : register(t2);

RWTexture2D<float4> irradianceMap : register(u0);
RWTexture2D<float2> distanceMap : register(u1);
RWTexture2D<float4> classificationMap : register(u2);

cbuffer FilterConstantBuffer : register(b0)
{
    uint rayCount;
    uint mode;          // 0 = relocation (classification only), 1 = irradiance and distances, 2 = irradiance only
    float unused0;
    float unused1;
};

#define DepthTileSize 16
#define GroupSize 256
#define ProbesPerRow 256
#define IrradianceTexels 7
#define ClassificationTexels 3

groupshared float4 sharedRays[GroupSize];
groupshared float3 sharedDirections[GroupSize];

[numthreads(GroupSize, 1, 1)]
void main(uint3 groupId : SV_GroupID, uint thread : SV_GroupIndex)
{
    const JobProbe probe = probes[groupId.x];
    const uint index = asuint(probe.Position.w);
    const uint firstRay = groupId.x * rayCount;
    // 1.5 times the diagonal of the largest cell the probe is a corner of, like DDGI. Shorter and open space looked
    // closer than the far corner of a cell, so probes were wrongly hidden from points there
    const float maxDistance = probe.Data.x;
    const uint2 row = uint2((index % ProbesPerRow), index / ProbesPerRow);

    const float3 axes[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };
    // Every thread owns a texel of the distance tile, the first six an axis of the ambient cube as well
    const float3 texelDirection = Decode((float2(thread % DepthTileSize, thread / DepthTileSize) + 0.5) / DepthTileSize);
    const float3 axis = axes[min(thread, 5u)];
    float2 moments = 0.0;
    float momentWeight = 0.0;
    float3 sum = 0.0;
    float weight = 0.0;
    uint backFaces = 0;

    // Relocation (thread 6): nearest back face, nearest and farthest front face
    float nearestBack = 100000.0;
    float3 nearestBackDirection = 0.0;
    float nearestFront = 100000.0;
    float3 nearestFrontDirection = 0.0;
    float farthestFront = 0.0;
    float3 farthestFrontDirection = 0.0;

    for (uint chunk = 0; chunk < rayCount; chunk += GroupSize)
    {
        sharedRays[thread] = rays[firstRay + chunk + thread];
        sharedDirections[thread] = rayDirections[chunk + thread].xyz;
        GroupMemoryBarrierWithGroupSync();

        for (uint i = 0; i < GroupSize; i++)
        {
            const float4 ray = sharedRays[i];
            const float3 direction = sharedDirections[i];
            const bool backFace = ray.a < 0.0;
            const float distance = abs(ray.a);
            if (mode != 0)
            {
                // A narrow lobe, sharp enough that a wall next to the probe doesn't blur into the open directions
                // Clamped like DDGI: averaging a wall at 0.7 m with the sky at 1000 m along a grazing direction
                // gave a huge variance, the visibility test then passed and the sky's light leaked past wall tops.
                // A back face counts at its distance: geometry is there, the probe must not see past it
                if (mode == 1)
                {
                    const float w = pow(max(dot(direction, texelDirection), 0.0), 50.0);
                    const float clamped = min(distance, maxDistance);
                    moments += float2(clamped, clamped * clamped) * w;
                    momentWeight += w;
                }
                // Cosine weighted average of the light around the axis, which is irradiance / pi like the sky's.
                // A back face's light is from the other side of the surface, it is left out instead of counted as
                // black, which made probes near geometry too dark
                if (thread < 6 && !backFace)
                {
                    const float w = max(dot(direction, axis), 0.0);
                    sum += ray.rgb * w;
                    weight += w;
                }
            }
            backFaces += backFace ? 1 : 0;
            if (mode == 0 && thread == 6)
            {
                if (backFace)
                {
                    if (distance < nearestBack)
                    {
                        nearestBack = distance;
                        nearestBackDirection = direction;
                    }
                }
                else
                {
                    if (distance < nearestFront)
                    {
                        nearestFront = distance;
                        nearestFrontDirection = direction;
                    }
                    if (distance > farthestFront)
                    {
                        farthestFront = distance;
                        farthestFrontDirection = direction;
                    }
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    const float backFaceShare = float(backFaces) / float(rayCount);
    if (mode == 0)
    {
        if (thread == 6)
        {
            const uint2 texel = uint2(row.x * ClassificationTexels, row.y);
            classificationMap[texel] = float4(nearestBackDirection * (nearestBack < 100000.0 ? nearestBack : 0.0), backFaceShare);
            classificationMap[texel + uint2(1, 0)] = float4(nearestFrontDirection * nearestFront, nearestFront);
            classificationMap[texel + uint2(2, 0)] = float4(farthestFrontDirection * farthestFront, farthestFront);
        }
        return;
    }

    if (thread < 6)
    {
        irradianceMap[uint2(row.x * IrradianceTexels + thread, row.y)] = float4(sum / max(weight, 0.000001), 1.0);
    }
    else if (thread == 6)
    {
        // A probe that sees back faces in more than a quarter of all directions is inside or behind geometry (DDGI's rule)
        irradianceMap[uint2(row.x * IrradianceTexels + 6, row.y)] = float4(probe.Offset.xyz, backFaceShare < 0.25 ? probe.Offset.w : 0.0);
    }
    if (mode == 1)
    {
        const uint2 tile = row * DepthTileSize;
        const float2 mean = moments / max(momentWeight, 0.000001);
        distanceMap[tile + uint2(thread % DepthTileSize, thread / DepthTileSize)] = saturate(mean / float2(maxDistance, maxDistance * maxDistance));
    }
}
