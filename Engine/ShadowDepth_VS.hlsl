cbuffer ConstantBuffer : register(b0)
{
    matrix LightViewProjection;
};

struct VS_INPUT
{
    float3 position : POSITION;
    float2 texcoord : TEXCOORD;
    float3 normal : NORMAL;
    row_major float4x4 transform : Transform;
};

// Texture coordinates for ShadowDither_PS, ignored by the depth only draws
struct VS_OUTPUT
{
    float4 position : SV_POSITION;
    float3 worldPos : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float2 texcoord : TEXCOORD2;
};

VS_OUTPUT main(VS_INPUT input)
{
    VS_OUTPUT output = (VS_OUTPUT) 0;
    const float4 world = mul(float4(input.position, 1.0), input.transform);
    output.worldPos = world.xyz;
    output.normal = mul(input.normal, (float3x3) input.transform);
    output.texcoord = input.texcoord;
    output.position = mul(world, LightViewProjection);
    return output;
}
