#include "ToneCurves.slang"

struct ExposurePushConstants {
    uint HdrTextureBindless;
    uint HistogramBufferBindless;
    uint ExposureBufferBindless;
    uint Width;
    uint Height;
    float MinLogLum;
    float InverseLogLumRange;
    float LogLumRange;
    float DeltaSec;
    float AdaptationSpeed;
    float TargetExposureScale;
    uint AutoExposureEnabled;
    float ManualExposureLinear;
    uint ForceInstantAdapt;
    float MinExposureScale;
    float MaxExposureScale;
    float MinMeteredLuminance;
    float MaxMeteredLuminance;
    float MeteredLowFraction;
    float MeteredHighFraction;
    float CompensatedFraction;
    uint ToneMapOperator;
    uint ToneCurveBufferBindless;
    uint TonyLutBindless;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> HistogramBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float> ExposureBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<ToneCurveSettings> ToneCurveBuffers[];

[[vk::push_constant]] ConstantBuffer<ExposurePushConstants> Push;

groupshared uint SharedBins[256];

uint ColorToHistogramBin(float3 HdrColor) {
    if (any(isnan(HdrColor)) || any(isinf(HdrColor))) {
        return 0u;
    }
    float Lum = dot(HdrColor, float3(0.2126, 0.7152, 0.0722));
    if (Lum < 0.0005) {
        return 0u;
    }
    float NormalizedLog = saturate((log2(Lum) - Push.MinLogLum) * Push.InverseLogLumRange);
    return uint(NormalizedLog * 254.0 + 1.0);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void BuildHistogram(uint3 DispatchThreadId : SV_DispatchThreadID, uint GroupIndex : SV_GroupIndex) {
    SharedBins[GroupIndex] = 0u;
    GroupMemoryBarrierWithGroupSync();

    if (DispatchThreadId.x < Push.Width && DispatchThreadId.y < Push.Height) {
        float2 Uv = (float2(DispatchThreadId.xy) + 0.5) /
                    float2(float(max(Push.Width, 1u)), float(max(Push.Height, 1u)));
        float3 Hdr =
            BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Uv, 0.0).rgb;
        uint Bin = ColorToHistogramBin(Hdr);
        InterlockedAdd(SharedBins[Bin], 1u);
    }

    GroupMemoryBarrierWithGroupSync();

    uint LocalCount = SharedBins[GroupIndex];
    if (LocalCount > 0u) {
        InterlockedAdd(
            HistogramBuffers[NonUniformResourceIndex(Push.HistogramBufferBindless)][GroupIndex],
            LocalCount);
    }
}

float MeteredLogLuminance() {
    float MeteredPixels = 0.0;
    for (uint Bin = 1u; Bin < 256u; ++Bin) {
        MeteredPixels += float(SharedBins[Bin]);
    }
    float PixelsBelowRange = MeteredPixels * Push.MeteredLowFraction;
    float PixelsInRange = MeteredPixels * max(Push.MeteredHighFraction - Push.MeteredLowFraction, 0.0);

    float WeightedBins = 0.0;
    float CountedPixels = 0.0;
    for (uint Bin = 1u; Bin < 256u; ++Bin) {
        float Pixels = float(SharedBins[Bin]);
        float Skipped = min(Pixels, PixelsBelowRange);
        PixelsBelowRange -= Skipped;
        float Counted = min(Pixels - Skipped, PixelsInRange - CountedPixels);
        WeightedBins += Counted * float(Bin - 1u);
        CountedPixels += Counted;
    }
    return WeightedBins / max(CountedPixels, 1.0) / 254.0 * Push.LogLumRange + Push.MinLogLum;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AdaptExposure(uint GroupIndex : SV_GroupIndex) {
    SharedBins[GroupIndex] = HistogramBuffers[NonUniformResourceIndex(Push.HistogramBufferBindless)][GroupIndex];
    HistogramBuffers[NonUniformResourceIndex(Push.HistogramBufferBindless)][GroupIndex] = 0u;
    GroupMemoryBarrierWithGroupSync();

    if (GroupIndex == 0u) {
        ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][1] = DisplayWhiteLight(
            Push.ToneMapOperator, ToneCurveBuffers[NonUniformResourceIndex(Push.ToneCurveBufferBindless)][0],
            Push.TonyLutBindless);
        if (Push.AutoExposureEnabled == 0u) {
            ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0] =
                Push.ManualExposureLinear;
            return;
        }

        float AverageLuminance = clamp(exp2(MeteredLogLuminance()), Push.MinMeteredLuminance, Push.MaxMeteredLuminance);
        float TargetExposure =
            clamp(pow(0.18 / AverageLuminance, Push.CompensatedFraction) * Push.TargetExposureScale,
                  Push.MinExposureScale, Push.MaxExposureScale);

        float PreviousExposure =
            ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0];
        if (Push.ForceInstantAdapt != 0u || PreviousExposure <= 0.0001) {
            ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0] =
                TargetExposure;
        } else {
            float T = saturate(1.0 - exp(-Push.DeltaSec * Push.AdaptationSpeed));
            ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0] =
                lerp(PreviousExposure, TargetExposure, T);
        }
    }
}
