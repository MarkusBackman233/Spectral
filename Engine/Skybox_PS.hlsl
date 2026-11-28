// Procedural sky: single scattering in a planet sized atmosphere (Rayleigh, Mie, ozone), Hillaire 2020 / Bruneton constants.
// sun.w == 1: renders the sky cubemap (only when the sun moves). The cubemap has no sun disc, because the directional
// light already lights the scene and the irradiance / specular / GI passes would count the sun twice.
// sun.w == 0: draws the cubemap behind the scene and adds the sun disc on top. sun.xyz is the light direction in both.
TextureCube skyboxMap : register(t0);


SamplerState samplerState : register(s0);
SamplerComparisonState cmpSampler : register(s1);
SamplerState cubeSampler : register(s2);
SamplerState clampSampler : register(s3);

struct PS_INPUT
{
    float4 localPos : TEXCOORD1;
    float4 position : SV_POSITION;
};

cbuffer GlobalPixelConstantBuffer : register(b0)
{
    float4 sun;
    float4 data; // x = time, y = roughness, w = sun intensity (the directional light's, taken as the sun above the atmosphere)
};

static const float PI = 3.14159265359;

// Lengths in meters
static const float EarthRadius = 6360e3;
static const float AtmosphereRadius = 6460e3;
static const float ViewerHeight = 200.0;

static const float3 RayleighScattering = float3(5.802e-6, 13.558e-6, 33.1e-6);
static const float RayleighScaleHeight = 8000.0;
static const float MieScattering = 3.996e-6;
static const float MieExtinction = 4.440e-6;
static const float MieScaleHeight = 1200.0;
static const float MieG = 0.8;
// Ozone only absorbs, it is what keeps the zenith blue at sunset instead of grey
static const float3 OzoneAbsorption = float3(0.650e-6, 1.881e-6, 0.085e-6);
static const float OzoneCenter = 25000.0;
static const float OzoneHalfWidth = 15000.0;

static const float3 GroundAlbedo = float3(0.12, 0.11, 0.10);
// Real sun is 0.27 degrees, a little bigger reads better on screen. The disc's radiance is spread to keep its illuminance
static const float SunAngularRadius = 0.0075;
// Light scattered more than once, as isotropic light from the sun reaching each sample (cheap stand-in for Hillaire's
// multiple scattering LUT). Single scattering alone leaves the zenith too dark and the sky's ambient light too weak
static const float MultipleScattering = 0.06;

static const int ViewSteps = 32;
static const int LightSteps = 8;

// Distance along the ray to the near and far intersection with a sphere at the origin, (-1, -1) for a miss
float2 RaySphere(float3 origin, float3 direction, float radius)
{
    float b = dot(origin, direction);
    float c = dot(origin, origin) - radius * radius;
    float discriminant = b * b - c;
    float s = sqrt(max(discriminant, 0.0));
    return discriminant < 0.0 ? float2(-1.0, -1.0) : float2(-b - s, -b + s);
}

// x = Rayleigh, y = Mie, z = ozone density at a height above the ground
float3 Densities(float height)
{
    return float3(
        exp(-height / RayleighScaleHeight),
        exp(-height / MieScaleHeight),
        max(0.0, 1.0 - abs(height - OzoneCenter) / OzoneHalfWidth));
}

float3 Extinction(float3 density)
{
    return RayleighScattering * density.x + MieExtinction * density.y + OzoneAbsorption * density.z;
}

float RayleighPhase(float cosTheta)
{
    return 3.0 / (16.0 * PI) * (1.0 + cosTheta * cosTheta);
}

// Cornette-Shanks, a Henyey-Greenstein that also has Mie's small backward lobe
float MiePhase(float cosTheta)
{
    float g2 = MieG * MieG;
    float k = 3.0 / (8.0 * PI) * (1.0 - g2) / (2.0 + g2);
    return k * (1.0 + cosTheta * cosTheta) / pow(max(1.0 + g2 - 2.0 * MieG * cosTheta, 1e-4), 1.5);
}

// Transmittance from a point to space, zero if the planet is in the way
float3 SunTransmittance(float3 position, float3 toSun)
{
    float2 ground = RaySphere(position, toSun, EarthRadius);
    float rayLength = RaySphere(position, toSun, AtmosphereRadius).y;
    float stepLength = rayLength / LightSteps;
    float3 opticalDepth = 0.0;
    for (int i = 0; i < LightSteps; ++i)
    {
        float3 samplePosition = position + toSun * ((i + 0.5) * stepLength);
        opticalDepth += Extinction(Densities(sqrt(dot(samplePosition, samplePosition)) - EarthRadius)) * stepLength;
    }
    return ground.x > 0.0 ? 0.0 : exp(-opticalDepth);
}

float Hash(float3 p)
{
    p = frac(p * 0.3183099 + 0.1);
    p *= 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

// Round stars of different brightness and tint on a grid of directions, so they don't change with the cubemap's texels
float3 Stars(float3 direction)
{
    const float cells = 160.0;
    float3 p = direction * cells;
    float3 cell = floor(p);
    float3 star = 0.0;
    if (Hash(cell) > 0.92)
    {
        float3 center = cell + float3(Hash(cell + 11.1), Hash(cell + 23.7), Hash(cell + 37.3)) * 0.6 + 0.2;
        float3 offset = p - center;
        // Only the part of the offset across the view direction, otherwise stars would stretch along the grid
        offset -= direction * dot(offset, direction);
        float brightness = pow(Hash(cell + 51.9), 12.0) * 2.0 + 0.01;
        float temperature = Hash(cell + 71.3);
        float3 tint = lerp(float3(1.0, 0.75, 0.55), float3(0.7, 0.8, 1.0), temperature);
        star = tint * brightness * exp(-dot(offset, offset) * 508.0);
    }
    return star;
}

float3 Atmosphere(float3 direction, float3 toSun)
{
    float3 origin = float3(0.0, EarthRadius + ViewerHeight, 0.0);
    float2 ground = RaySphere(origin, direction, EarthRadius);
    bool hitsGround = ground.x > 0.0;
    float rayLength = hitsGround ? ground.x : RaySphere(origin, direction, AtmosphereRadius).y;

    float cosTheta = dot(direction, toSun);
    float rayleighPhase = RayleighPhase(cosTheta);
    float miePhase = MiePhase(cosTheta);

    float3 inScattered = 0.0;
    float3 transmittance = 1.0;
    float previousT = 0.0;
    for (int i = 0; i < ViewSteps; ++i)
    {
        // Quadratic steps, short ones near the viewer where the air is dense and the horizon needs them
        float t = rayLength * pow((i + 1.0) / ViewSteps, 2.0);
        float stepLength = t - previousT;
        float3 samplePosition = origin + direction * (previousT + stepLength * 0.5);
        previousT = t;

        float3 density = Densities(length(samplePosition) - EarthRadius);
        float3 extinction = Extinction(density);
        float3 rayleigh = RayleighScattering * density.x;
        float mie = MieScattering * density.y;
        float3 scattering = rayleigh * rayleighPhase + mie * miePhase + (rayleigh + mie) * MultipleScattering;
        float3 stepTransmittance = exp(-extinction * stepLength);

        // Integrated over the step instead of a point sample (Hillaire), stays right for long thick steps at the horizon
        float3 light = scattering * SunTransmittance(samplePosition, toSun);
        inScattered += transmittance * (light - light * stepTransmittance) / max(extinction, 1e-9);
        transmittance *= stepTransmittance;
    }
    const float sunIlluminance = data.w;
    float3 color = inScattered * sunIlluminance;

    if (hitsGround)
    {
        // Lambertian ground lit by the sun and roughly by the sky above it, seen through the air in front of it
        float3 groundPosition = origin + direction * rayLength;
        float3 groundNormal = normalize(groundPosition);
        float sunCos = saturate(dot(groundNormal, toSun));
        float3 groundLight = SunTransmittance(groundPosition, toSun) * sunCos + 0.15 * saturate(toSun.y + 0.1);
        color += transmittance * GroundAlbedo / PI * groundLight * sunIlluminance;
    }
    else
    {
        // Stars and a faint night sky glow fade in once the sun is below the horizon
        float night = saturate(-toSun.y * 8.0);
        color += (Stars(direction) + float3(0.0008, 0.0012, 0.0025)) * transmittance * night;
    }
    return color;
}

// angle = between the pixel's direction and the sun, edge = its change to the next pixel (fwidth, taken outside the
// branch that skips this away from the sun)
float3 SunDisc(float angle, float edge, float3 toSun)
{
    float coverage = 1.0 - smoothstep(SunAngularRadius - edge, SunAngularRadius + edge, angle);
    // Limb darkening, the sun's edge is about half as bright as its center. Averages 0.8 over the disc
    float r = saturate(angle / SunAngularRadius);
    float limb = (1.0 - 0.6 * (1.0 - sqrt(1.0 - r * r))) / 0.8;
    // Radiance = illuminance / solid angle, so the disc carries the same light as the directional light
    float solidAngle = 2.0 * PI * (1.0 - cos(SunAngularRadius));
    float3 origin = float3(0.0, EarthRadius + ViewerHeight, 0.0);
    // Kept under the half float maximum of the HDR target, a brighter value would turn into infinity in bloom
    return min(SunTransmittance(origin, toSun) * (data.w / solidAngle) * limb, 60000.0) * coverage;
}

float4 main(PS_INPUT input) : SV_TARGET
{
    float3 fragmentDirection = normalize(input.localPos.xyz);
    float3 toSun = -normalize(sun.xyz);

    if (sun.w == 1.0f)
    {
        return float4(Atmosphere(fragmentDirection, toSun), 1.0);
    }
    float3 color = skyboxMap.SampleLevel(samplerState, fragmentDirection, 0).rgb;
    // The disc's transmittance loop only runs near the sun: every pixel of the screen goes through this shader
    float angle = acos(clamp(dot(fragmentDirection, toSun), -1.0, 1.0));
    float edge = max(fwidth(angle), 1e-5);
    [branch]
    if (angle < SunAngularRadius + edge)
    {
        color += SunDisc(angle, edge, toSun);
    }
    return float4(color, 1.0f);
}
