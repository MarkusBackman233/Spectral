// Auto exposure, step 2: meters the histogram from AutoExposureHistogram_CS and moves the exposure toward it.
// One group. The exposure (EV) stays on the GPU and Tonemap_PS reads it, no read back.

#define BIN_COUNT 128

RWStructuredBuffer<uint> histogram : register(u0);
RWStructuredBuffer<float> exposure : register(u1); // [0] = current EV, compensation included

cbuffer AutoExposureConstantBuffer : register(b0)
{
    float4 histogramRange;  // x = min log2 luminance, y = 1 / (max - min), zw = image size
    float4 exposureLimits;  // x = min EV, y = max EV, z = compensation EV
    float4 adaptation;      // x = delta time, y = bright adapt speed, z = dark adapt speed, w = 1 snap to the target
};

// Average the pixels between these percentiles: the darkest part (shadows, black) and the brightest (lamps,
// the sun, specular highlights) would pull the exposure around without making the image look better
static const float LowPercentile = 0.1;
static const float HighPercentile = 0.9;
// The average luminance is exposed to middle grey
static const float MiddleGrey = 0.18;

groupshared float bins[BIN_COUNT];

[numthreads(BIN_COUNT, 1, 1)]
void main(uint groupIndex : SV_GroupIndex)
{
    bins[groupIndex] = (float)histogram[groupIndex];
    histogram[groupIndex] = 0;
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0)
    {
        float total = 0.0;
        for (uint i = 1; i < BIN_COUNT; ++i)
        {
            total += bins[i];
        }

        float current = exposure[0];
        // An all black image keeps the exposure it had
        if (total > 0.0)
        {
            const float low = total * LowPercentile;
            const float high = total * HighPercentile;
            float below = 0.0;
            float weightSum = 0.0;
            float logSum = 0.0;
            for (uint bin = 1; bin < BIN_COUNT; ++bin)
            {
                // The part of this bin's pixels that falls between the two percentiles
                const float inside = max(min(below + bins[bin], high) - max(below, low), 0.0);
                below += bins[bin];
                const float logLuminance = histogramRange.x + ((bin - 0.5) / (BIN_COUNT - 2)) / histogramRange.y;
                logSum += logLuminance * inside;
                weightSum += inside;
            }
            const float averageLog = logSum / max(weightSum, 1e-6);
            const float target = clamp(log2(MiddleGrey) - averageLog, exposureLimits.x, exposureLimits.y) + exposureLimits.z;

            if (adaptation.w > 0.5 || !(abs(current) < 100.0))
            {
                current = target;
            }
            else
            {
                // Exponential approach, frame rate independent. A lower target EV means the view got brighter
                const float speed = target < current ? adaptation.y : adaptation.z;
                const float blend = speed > 0.0 ? 1.0 - exp(-adaptation.x * speed) : 1.0;
                current = lerp(current, target, blend);
            }
        }
        exposure[0] = current;
    }
}
