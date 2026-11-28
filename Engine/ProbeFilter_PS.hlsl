// Turns a reflection probe's captured cube map (standard D3D face layout) into the two maps PBR_PS reads:
// irradiance (cosine weighted average of the incoming light, already divided by pi like the sky's / PI in PBR_PS)
// and prefiltered specular (GGX, one roughness per mip, roughness = mip / (mips - 1)).
// Drawn with the fullscreen quad once per cube face and mip

TextureCube captureMap : register(t0);
SamplerState cubeSampler : register(s2);

cbuffer ProbeFilterConstantBuffer : register(b0)
{
    float4 filterSettings; // x = face, y = 0 irradiance / 1 specular, z = roughness, w = capture resolution
};

struct PSInput
{
    float4 Pos : SV_Position;
    float2 tex : TEXCOORD0;
};

#define PI 3.14159265

// Direction through a texel of a D3D cube map face (u right, v down)
float3 CubeDirection(uint face, float2 uv)
{
    const float2 st = uv * 2.0 - 1.0;
    float3 direction;
    switch (face)
    {
    case 0: direction = float3(1.0, -st.y, -st.x); break;
    case 1: direction = float3(-1.0, -st.y, st.x); break;
    case 2: direction = float3(st.x, 1.0, st.y); break;
    case 3: direction = float3(st.x, -1.0, -st.y); break;
    case 4: direction = float3(st.x, -st.y, 1.0); break;
    default: direction = float3(-st.x, -st.y, -1.0); break;
    }
    return normalize(direction);
}

float RadicalInverse(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 Hammersley(uint i, uint count)
{
    return float2(float(i) / float(count), RadicalInverse(i));
}

void TangentBasis(float3 n, out float3 tangent, out float3 bitangent)
{
    const float3 up = abs(n.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    tangent = normalize(cross(up, n));
    bitangent = cross(n, tangent);
}

float3 Irradiance(float3 n)
{
    float3 tangent, bitangent;
    TangentBasis(n, tangent, bitangent);

    // Cosine weighted directions, the plain average of what they see is the irradiance / pi.
    // A blurred mip keeps 256 samples smooth
    const uint sampleCount = 256;
    const float sourceMip = max(log2(filterSettings.w) - 4.0, 0.0);
    float3 sum = 0.0;
    for (uint i = 0; i < sampleCount; i++)
    {
        const float2 xi = Hammersley(i, sampleCount);
        const float r = sqrt(xi.x);
        const float phi = 2.0 * PI * xi.y;
        const float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(1.0 - xi.x, 0.0)));
        const float3 direction = tangent * local.x + bitangent * local.y + n * local.z;
        sum += captureMap.SampleLevel(cubeSampler, direction, sourceMip).rgb;
    }
    return sum / sampleCount;
}

float3 PrefilteredSpecular(float3 n, float roughness)
{
    float3 tangent, bitangent;
    TangentBasis(n, tangent, bitangent);

    // GGX importance sampling with view = normal = reflection (split sum). Each sample reads a mip that covers the
    // solid angle it stands for, which keeps 64 samples free of fireflies
    const uint sampleCount = 64;
    const float a = roughness * roughness;
    const float texelSolidAngle = 4.0 * PI / (6.0 * filterSettings.w * filterSettings.w);
    float3 sum = 0.0;
    float weight = 0.0;
    for (uint i = 0; i < sampleCount; i++)
    {
        const float2 xi = Hammersley(i, sampleCount);
        const float phi = 2.0 * PI * xi.x;
        const float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
        const float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0)); // cosTheta can round to just above 1
        const float3 h = tangent * (sinTheta * cos(phi)) + bitangent * (sinTheta * sin(phi)) + n * cosTheta;
        const float3 l = normalize(2.0 * dot(n, h) * h - n);
        const float nDotL = dot(n, l);
        if (nDotL > 0.0)
        {
            const float nDotH = saturate(dot(n, h));
            const float d = a * a / (PI * pow(nDotH * nDotH * (a * a - 1.0) + 1.0, 2.0));
            const float pdf = d * 0.25 + 0.0001; // n = v, so pdf = D * nDotH / (4 * hDotV) = D / 4
            const float sampleSolidAngle = 1.0 / (float(sampleCount) * pdf);
            const float mip = 0.5 * log2(sampleSolidAngle / texelSolidAngle) + 1.0;
            sum += captureMap.SampleLevel(cubeSampler, l, max(mip, 0.0)).rgb * nDotL;
            weight += nDotL;
        }
    }
    // A perfect mirror is the capture itself. Picked at the end, an early return before the loop makes the compiler warn
    return roughness <= 0.0 ? captureMap.SampleLevel(cubeSampler, n, 0).rgb : sum / max(weight, 0.0001);
}

float4 main(PSInput input) : SV_TARGET
{
    const float3 direction = CubeDirection((uint) filterSettings.x, input.tex);
    const float3 color = filterSettings.y < 0.5 ? Irradiance(direction) : PrefilteredSpecular(direction, filterSettings.z);
    return float4(color, 1.0);
}
