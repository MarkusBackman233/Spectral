// Linear blend skinning, writes the animated vertices straight into the vertex buffer of the skinned mesh

// Same layout as Mesh::Vertex
struct SourceVertex
{
    float3 position;
    uint color;
    float2 uv;
    float3 normal;
    float3 tangent;
};

// Same layout as Mesh::SkinWeight
struct SkinWeight
{
    uint4 boneIndices;
    float4 weights;
};

struct Bone
{
    row_major float4x4 transform;
};

StructuredBuffer<SourceVertex> SourceVertices : register(t0);
StructuredBuffer<SkinWeight> SkinWeights : register(t1);
StructuredBuffer<Bone> Bones : register(t2);
RWByteAddressBuffer OutputVertices : register(u0);

cbuffer SkinningConstants : register(b0)
{
    // Used for vertices without weights, the transform of the mesh's node
    row_major float4x4 UnweightedTransform;
    uint VertexCount;
    uint BoneCount;
    uint2 Padding;
};

static const uint VertexStride = 48;

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    if (index >= VertexCount)
    {
        return;
    }

    const SourceVertex vertex = SourceVertices[index];
    const SkinWeight skin = SkinWeights[index];

    float4x4 blended = 0;
    float totalWeight = 0;
    [unroll]
    for (uint i = 0; i < 4; i++)
    {
        if (skin.weights[i] > 0 && skin.boneIndices[i] < BoneCount)
        {
            blended += Bones[skin.boneIndices[i]].transform * skin.weights[i];
            totalWeight += skin.weights[i];
        }
    }

    if (totalWeight > 0)
    {
        blended /= totalWeight;
    }
    else
    {
        blended = UnweightedTransform;
    }

    const float3 position = mul(float4(vertex.position, 1.0), blended).xyz;
    float3 normal = mul(vertex.normal, (float3x3) blended);
    float3 tangent = mul(vertex.tangent, (float3x3) blended);
    normal = dot(normal, normal) > 0 ? normalize(normal) : normal;
    tangent = dot(tangent, tangent) > 0 ? normalize(tangent) : tangent;

    const uint address = index * VertexStride;
    OutputVertices.Store3(address, asuint(position));
    OutputVertices.Store3(address + 12, uint3(vertex.color, asuint(vertex.uv)));
    OutputVertices.Store3(address + 24, asuint(normal));
    OutputVertices.Store3(address + 36, asuint(tangent));
}
