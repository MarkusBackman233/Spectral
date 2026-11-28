// Auto exposure, step 1: histogram of the HDR image's log2 luminance, weighted toward the screen center.
// AutoExposureAdapt_CS reads it, picks the exposure and clears it for the next frame.

#define BIN_COUNT 128

Texture2D<float4> hdrMap : register(t0);
RWStructuredBuffer<uint> histogram : register(u0);

cbuffer AutoExposureConstantBuffer : register(b0)
{
    float4 histogramRange;  // x = min log2 luminance, y = 1 / (max - min), zw = image size
    float4 exposureLimits;  // x = min EV, y = max EV, z = compensation EV
    float4 adaptation;      // x = delta time, y = bright adapt speed, z = dark adapt speed, w = 1 snap to the target
};

groupshared uint groupBins[BIN_COUNT];

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex < BIN_COUNT)
    {
        groupBins[groupIndex] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    const float2 size = histogramRange.zw;
    if (id.x < (uint)size.x && id.y < (uint)size.y)
    {
        const float3 color = hdrMap.Load(int3(id.xy, 0)).rgb;
        const float luminance = dot(color, float3(0.2126, 0.7152, 0.0722));
        // Bin 0 holds black (and anything darker than the range), the metering skips it
        uint bin = 0;
        if (luminance > 1e-6)
        {
            const float position = saturate((log2(luminance) - histogramRange.x) * histogramRange.y);
            bin = (uint)(position * (BIN_COUNT - 2)) + 1;
        }
        // Center weighted metering, the edges of the screen count a quarter as much as the middle
        const float2 offset = (id.xy + 0.5) / size - 0.5;
        const float weight = lerp(1.0, 0.25, saturate(dot(offset, offset) * 4.0));
        InterlockedAdd(groupBins[bin], (uint)(weight * 64.0));
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex < BIN_COUNT && groupBins[groupIndex] > 0)
    {
        InterlockedAdd(histogram[groupIndex], groupBins[groupIndex]);
    }
}
