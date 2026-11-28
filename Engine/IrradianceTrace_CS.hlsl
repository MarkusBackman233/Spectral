// Baking the probes of a GI volume (IrradianceVolumeManager): traces rayCount rays from every probe of the job through
// the static scene (built on the CPU, see ProbeRayScene) and stores what each ray saw. The scene is a two level BVH:
// the top level holds the instances, each instance points at its mesh's BVH in the mesh's local space.
// IrradianceFilter_CS turns the rays into the probe's ambient cube, distances and relocation data
#include "common.hlsli"

struct BvhNode
{
    float3 Min;
    uint LeftOrFirst;   // inner node: index of the left child, the right one follows. Leaf: first triangle or instance
    float3 Max;
    uint Count;         // triangles or instances in a leaf, 0 for inner nodes
};

// In the mesh's local space
struct RayTriangle
{
    float4 Vertex;
    float4 Edge1;
    float4 Edge2;
    float4 Normal;      // front side, picked by the vertex normals so it doesn't depend on winding
};

struct RayInstance
{
    float4 WorldToLocal[3]; // local = float3(dot(row.xyz, world) + row.w, ...)
    uint NodeOffset;        // the mesh's BVH in meshNodes and its triangles
    uint TriangleOffset;
    uint Material;
    uint Unused;
};

struct RayLight
{
    float4 Position;    // w = range
    float4 Direction;   // w = 1 if it casts shadows
    float4 Color;       // rgb, w = attenuation
    float4 Data;        // x = type (0 point, 1 directional, 2 spot), y, z = cos inner and outer cone
};

struct JobProbe
{
    float4 Position;    // xyz = world position, w = probe index
    float4 Offset;      // xyz = moved out of geometry by, w = level + 1, 0 if unused
    float4 Data;        // x = longest distance the distance map holds
};

StructuredBuffer<BvhNode> topNodes : register(t0);
StructuredBuffer<RayInstance> instances : register(t1);
StructuredBuffer<BvhNode> meshNodes : register(t2);
StructuredBuffer<RayTriangle> triangles : register(t3);
StructuredBuffer<float4> materials : register(t4);      // rgb = diffuse albedo (linear, times 1 - metallic), a = coverage
StructuredBuffer<RayLight> lights : register(t5);
StructuredBuffer<JobProbe> probes : register(t6);
StructuredBuffer<float4> rayDirections : register(t7);
TextureCube skyMap : register(t8);
TextureCube skyIrradianceMap : register(t9);
// The volume so far (IrradianceVolume.hlsli), the irradiance is a copy so this pass can write the real one
Texture2D<float4> volumeIrradianceMap : register(t10);
Texture2D<float2> volumeDistanceMap : register(t11);
StructuredBuffer<uint> volumeSides : register(t12);
StructuredBuffer<uint2> volumeChunks : register(t13);
StructuredBuffer<uint> volumeEntries : register(t14);
StructuredBuffer<uint4> volumeCells : register(t15);

RWStructuredBuffer<float4> rays : register(u0);         // rgb = light arriving along the ray, a = distance, negative for a back face

SamplerState linearSampler : register(s0);

cbuffer TraceConstantBuffer : register(b0)
{
    uint probeCount;
    uint rayCount;
    uint lightCount;
    uint mode;              // 0 = geometry only (relocation), 1 = direct light, 2 = direct light and the volume's light
    float4 volumeOrigin;    // xyz = first probe, w = finest spacing
    float4 volumeCounts;    // xyz = chunks per axis, w = intensity
    float4 volumeBoxMin;
    float4 volumeBoxMax;
    float4 sceneSettings;   // x = longest ray (scene diagonal), y = sky mip, z = side map voxels per cell edge, w = finest cells per chunk edge
};

#define PI 3.14159265
#define TopStack 32
#define MeshStack 40
#define NoHit 0xFFFFFFFF
#define SkyDistance 1000.0

float Hash(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352d;
    value ^= value >> 15;
    value *= 0x846ca68b;
    value ^= value >> 16;
    return float(value) / 4294967295.0;
}

bool HitBox(float3 origin, float3 inverseDirection, float3 boxMin, float3 boxMax, float maxDistance, out float entry)
{
    const float3 t0 = (boxMin - origin) * inverseDirection;
    const float3 t1 = (boxMax - origin) * inverseDirection;
    const float3 near = min(t0, t1);
    const float3 far = max(t0, t1);
    entry = max(max(near.x, near.y), max(near.z, 0.0));
    const float exit = min(min(far.x, far.y), min(far.z, maxDistance));
    return entry <= exit;
}

float3 SafeInverse(float3 direction)
{
    return 1.0 / (abs(direction) > 0.0000001 ? direction : 0.0000001);
}

// One instance's mesh, in its local space. The direction isn't normalized there, so t is the world distance and hits
// of different instances compare directly. Triangles of materials with a coverage below 1 (alpha cut out leaves,
// fences) are hit that share of the time, the same for every ray through the same spot
void TraceMesh(uint instanceIndex, float3 worldOrigin, float3 worldDirection, bool anyHit, uint seed,
    inout float hitDistance, inout uint hitTriangle, inout uint hitInstance)
{
    const RayInstance instance = instances[instanceIndex];
    const float3 origin = float3(dot(instance.WorldToLocal[0].xyz, worldOrigin) + instance.WorldToLocal[0].w,
                                 dot(instance.WorldToLocal[1].xyz, worldOrigin) + instance.WorldToLocal[1].w,
                                 dot(instance.WorldToLocal[2].xyz, worldOrigin) + instance.WorldToLocal[2].w);
    const float3 direction = float3(dot(instance.WorldToLocal[0].xyz, worldDirection),
                                    dot(instance.WorldToLocal[1].xyz, worldDirection),
                                    dot(instance.WorldToLocal[2].xyz, worldDirection));
    const float3 inverseDirection = SafeInverse(direction);
    const float coverage = materials[instance.Material].a;

    uint stack[MeshStack];
    uint stackSize = 0;
    uint node = 0;
    float entry;
    const BvhNode root = meshNodes[instance.NodeOffset];
    bool done = !HitBox(origin, inverseDirection, root.Min, root.Max, hitDistance, entry);
    [loop]
    while (!done)
    {
        const BvhNode current = meshNodes[instance.NodeOffset + node];
        bool found = false;
        if (current.Count > 0)
        {
            for (uint i = 0; i < current.Count; i++)
            {
                const uint index = instance.TriangleOffset + current.LeftOrFirst + i;
                const RayTriangle tri = triangles[index];
                // Möller-Trumbore, both sides
                const float3 p = cross(direction, tri.Edge2.xyz);
                const float determinant = dot(tri.Edge1.xyz, p);
                if (abs(determinant) < 0.000000001)
                {
                    continue;
                }
                const float inverseDeterminant = 1.0 / determinant;
                const float3 s = origin - tri.Vertex.xyz;
                const float u = dot(s, p) * inverseDeterminant;
                const float3 q = cross(s, tri.Edge1.xyz);
                const float v = dot(direction, q) * inverseDeterminant;
                const float t = dot(tri.Edge2.xyz, q) * inverseDeterminant;
                if (u < 0.0 || v < 0.0 || u + v > 1.0 || t <= 0.0 || t >= hitDistance)
                {
                    continue;
                }
                if (coverage < 0.999 && Hash(index * 9781u + instanceIndex * 6271u + seed) > coverage)
                {
                    continue;
                }
                hitDistance = t;
                hitTriangle = index;
                hitInstance = instanceIndex;
                found = true;
                if (anyHit)
                {
                    break;
                }
            }
        }
        else
        {
            // Nearer child first, the other one is pushed
            const uint left = current.LeftOrFirst;
            const uint right = left + 1;
            const BvhNode leftNode = meshNodes[instance.NodeOffset + left];
            const BvhNode rightNode = meshNodes[instance.NodeOffset + right];
            float leftEntry, rightEntry;
            const bool hitLeft = HitBox(origin, inverseDirection, leftNode.Min, leftNode.Max, hitDistance, leftEntry);
            const bool hitRight = HitBox(origin, inverseDirection, rightNode.Min, rightNode.Max, hitDistance, rightEntry);
            if (hitLeft && hitRight)
            {
                const bool leftFirst = leftEntry <= rightEntry;
                node = leftFirst ? left : right;
                if (stackSize < MeshStack)
                {
                    stack[stackSize] = leftFirst ? right : left;
                    stackSize++;
                }
                continue;
            }
            if (hitLeft || hitRight)
            {
                node = hitLeft ? left : right;
                continue;
            }
        }
        done = stackSize == 0 || (anyHit && found);
        if (!done)
        {
            stackSize--;
            node = stack[stackSize];
        }
    }
}

// Closest hit, or any hit for shadow rays
bool Trace(float3 origin, float3 direction, float maxDistance, bool anyHit, uint seed, out float hitDistance, out uint hitTriangle, out uint hitInstance)
{
    hitDistance = maxDistance;
    hitTriangle = NoHit;
    hitInstance = 0;
    const float3 inverseDirection = SafeInverse(direction);
    uint stack[TopStack];
    uint stackSize = 0;
    uint node = 0;
    float entry;
    // No early returns, they make the compiler warn about the loop
    bool done = !HitBox(origin, inverseDirection, topNodes[0].Min, topNodes[0].Max, maxDistance, entry);
    [loop]
    while (!done)
    {
        const BvhNode current = topNodes[node];
        if (current.Count > 0)
        {
            for (uint i = 0; i < current.Count; i++)
            {
                TraceMesh(current.LeftOrFirst + i, origin, direction, anyHit, seed, hitDistance, hitTriangle, hitInstance);
                if (anyHit && hitTriangle != NoHit)
                {
                    break;
                }
            }
        }
        else
        {
            const uint left = current.LeftOrFirst;
            const uint right = left + 1;
            float leftEntry, rightEntry;
            const bool hitLeft = HitBox(origin, inverseDirection, topNodes[left].Min, topNodes[left].Max, hitDistance, leftEntry);
            const bool hitRight = HitBox(origin, inverseDirection, topNodes[right].Min, topNodes[right].Max, hitDistance, rightEntry);
            if (hitLeft && hitRight)
            {
                const bool leftFirst = leftEntry <= rightEntry;
                node = leftFirst ? left : right;
                if (stackSize < TopStack)
                {
                    stack[stackSize] = leftFirst ? right : left;
                    stackSize++;
                }
                continue;
            }
            if (hitLeft || hitRight)
            {
                node = hitLeft ? left : right;
                continue;
            }
        }
        done = stackSize == 0 || (anyHit && hitTriangle != NoHit);
        if (!done)
        {
            stackSize--;
            node = stack[stackSize];
        }
    }
    return hitTriangle != NoHit;
}

// World space front side of a hit triangle. Normals go through the inverse transpose of local to world, which is
// the transpose of the world to local rows
float3 HitNormal(uint hitTriangle, uint hitInstance)
{
    const float3 normal = triangles[hitTriangle].Normal.xyz;
    const RayInstance instance = instances[hitInstance];
    return normalize(normal.x * instance.WorldToLocal[0].xyz + normal.y * instance.WorldToLocal[1].xyz + normal.z * instance.WorldToLocal[2].xyz);
}

bool Occluded(float3 origin, float3 direction, float distance, uint seed)
{
    float hitDistance;
    uint hitTriangle, hitInstance;
    return Trace(origin, direction, distance, true, seed, hitDistance, hitTriangle, hitInstance);
}

// Same as PBR_PS: fades point and spot lights to exactly zero at their range
float RangeFalloff(float distanceSquared, float range)
{
    const float ratio = distanceSquared / (range * range);
    const float window = saturate(1.0 - ratio * ratio);
    return window * window;
}

// Diffuse light from the lights at a surface, with shadow rays instead of shadow maps. Lit like PBR_PS does it
float3 DirectLight(float3 position, float3 normal, uint seed)
{
    float3 result = 0.0;
    const float3 origin = position + normal * 0.002;
    for (uint i = 0; i < lightCount; i++)
    {
        const RayLight light = lights[i];
        float3 toLight;
        float distance;
        float intensity;
        if (light.Data.x > 0.5 && light.Data.x < 1.5)
        {
            toLight = normalize(-light.Direction.xyz);
            distance = sceneSettings.x;
            // The sun's scale in PBR_PS
            intensity = light.Color.w * 0.025;
        }
        else
        {
            const float3 offset = light.Position.xyz - position;
            const float distanceSquared = max(dot(offset, offset), 0.0001);
            distance = sqrt(distanceSquared);
            toLight = offset / distance;
            intensity = light.Color.w / distanceSquared * RangeFalloff(distanceSquared, light.Position.w);
            if (light.Data.x > 1.5)
            {
                const float cone = saturate((dot(-toLight, normalize(light.Direction.xyz)) - light.Data.z) / max(light.Data.y - light.Data.z, 0.0001));
                intensity *= cone * cone;
            }
        }
        const float nDotL = dot(normal, toLight);
        if (nDotL <= 0.0 || intensity < 0.00001)
        {
            continue;
        }
        // Lights without a shadow map shine through walls in the frame as well. The sun always has one
        const bool castsShadow = light.Direction.w > 0.5 || (light.Data.x > 0.5 && light.Data.x < 1.5);
        if (castsShadow && Occluded(origin, toLight, distance - 0.004, seed + i * 7919u))
        {
            continue;
        }
        result += light.Color.rgb * (intensity * nDotL / PI);
    }
    return result;
}

// ---- The volume's light at a hit, the same as in PBR_PS (IrradianceVolume.hlsli)
#define GI_ORIGIN volumeOrigin
#define GI_CHUNKS volumeCounts.xyz
#define GI_CHUNK_CELLS sceneSettings.w
#define GI_SIDE_RESOLUTION sceneSettings.z
#define GI_BOX_MIN volumeBoxMin.xyz
#define GI_BOX_MAX volumeBoxMax.xyz
#define GI_INTENSITY volumeCounts.w
#define GI_BAKED true
#include "IrradianceVolume.hlsli"

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint jobProbe = id.x / rayCount;
    const uint ray = id.x % rayCount;
    if (jobProbe >= probeCount)
    {
        return;
    }
    const JobProbe probe = probes[jobProbe];
    const float3 origin = probe.Position.xyz;
    const float3 direction = rayDirections[ray].xyz;
    const uint seed = asuint(probe.Position.w) * 2654435761u + ray * 40503u;

    float hitDistance;
    uint hitTriangle, hitInstance;
    float4 result;
    if (!Trace(origin, direction, sceneSettings.x, false, seed, hitDistance, hitTriangle, hitInstance))
    {
        // The sky, blurred to about the detail the old 32 x 32 captures saw so a small sun doesn't make some rays very bright
        const float3 sky = mode > 0 ? skyMap.SampleLevel(linearSampler, direction, sceneSettings.y).rgb : 0.0;
        result = float4(sky, SkyDistance);
    }
    else
    {
        const float3 normal = HitNormal(hitTriangle, hitInstance);
        // Seeing a surface from behind means looking at it from inside a solid or from the wrong side of a wall,
        // its light doesn't belong to the probe's side. Kept as a negative distance
        if (dot(normal, direction) > 0.0)
        {
            result = float4(0.0, 0.0, 0.0, -max(hitDistance, 0.001));
        }
        else
        {
            float3 light = 0.0;
            if (mode > 0)
            {
                const float3 albedo = materials[instances[hitInstance].Material].rgb;
                const float3 position = origin + direction * hitDistance;
                light = DirectLight(position, normal, seed);
                // Later bounces add the light the volume gathered so far, the sky's light outside of it. Both are
                // irradiance / pi, which times the albedo is the diffuse light leaving the surface
                if (mode > 1)
                {
                    float weight;
                    const float3 volume = SampleIrradianceVolume(position, normal, -direction, 0.0, weight);
                    const float3 sky = skyIrradianceMap.SampleLevel(linearSampler, normal, 0).rgb / PI;
                    light += lerp(sky, volume, weight);
                }
                light *= albedo;
            }
            result = float4(light, max(hitDistance, 0.001));
        }
    }
    rays[id.x] = result;
}
