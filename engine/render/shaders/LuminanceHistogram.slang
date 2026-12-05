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
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> HistogramBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float> ExposureBuffers[];

[[vk::push_constant]] ConstantBuffer<ExposurePushConstants> Push;

// Range the metered average luminance is held to before the tuning's compensation clamp (about -4.6 to +4 stops
// around 1.0), so a black or blown-out frame cannot drive the exposure to extremes.
static const float MinMeteredLuminance = 0.04;
static const float MaxMeteredLuminance = 16.0;

groupshared uint SharedBins[256];
groupshared float SharedWeighted[256];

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

[shader("compute")]
[numthreads(256, 1, 1)]
void AdaptExposure(uint GroupIndex : SV_GroupIndex) {
    uint CountForBin =
        HistogramBuffers[NonUniformResourceIndex(Push.HistogramBufferBindless)][GroupIndex];
    SharedBins[GroupIndex] = CountForBin;
    SharedWeighted[GroupIndex] = float(CountForBin) * float(GroupIndex);

    // Reset histogram bin for next frame immediately
    HistogramBuffers[NonUniformResourceIndex(Push.HistogramBufferBindless)][GroupIndex] = 0u;
    GroupMemoryBarrierWithGroupSync();

    for (uint Cutoff = 128u; Cutoff > 0u; Cutoff >>= 1u) {
        if (GroupIndex < Cutoff) {
            SharedWeighted[GroupIndex] += SharedWeighted[GroupIndex + Cutoff];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (GroupIndex == 0u) {
        if (Push.AutoExposureEnabled == 0u) {
            ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0] =
                Push.ManualExposureLinear;
            return;
        }

        float TotalPixels = float(max(Push.Width * Push.Height, 1u));
        float NonBlackPixels = max(TotalPixels - float(SharedBins[0]), 1.0);
        float WeightedAverageBin = (SharedWeighted[0] / NonBlackPixels) - 1.0;
        float AverageLogLuminance =
            (clamp(WeightedAverageBin, 0.0, 254.0) / 254.0) * Push.LogLumRange + Push.MinLogLum;
        float AverageLuminance = clamp(exp2(AverageLogLuminance), MinMeteredLuminance, MaxMeteredLuminance);
        // The HDR target is already pre-exposed by the camera's EV100, so this is the auto-exposure adjustment
        // on top of it, clamped to the tuning's [Min, Max] compensation stops.
        float TargetExposure =
            clamp((0.18 / AverageLuminance) * Push.TargetExposureScale, Push.MinExposureScale, Push.MaxExposureScale);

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
