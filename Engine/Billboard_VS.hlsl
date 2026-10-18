struct VS_INPUT
{
    float3 pos : POSITION;
    float size : SIZE;
    matrix transform : Transform;
    uint instanceID : SV_InstanceID;
};
struct VS_OUTPUT
{
    float3 pos : POSITION;
    nointerpolation float size : SIZE;
    nointerpolation uint instanceID : TEXCOORD0;
    nointerpolation float3 center : TEXCOORD1;
};

VS_OUTPUT main(VS_INPUT input)
{
    VS_OUTPUT output;
    output.pos = mul(input.transform, float4(input.pos, 1.0f)).xyz;
    output.size = input.size;
    output.instanceID = input.instanceID;
    output.center = mul(input.transform, float4(float3(0.0, 3.5, 0.0), 1.0f)).xyz;
    return output;
}