import PbrCommon;
#include "LocalExposureGrid.slang"

struct LocalExposureBindings {
    SamplerState LinearClamp;
    StructuredBuffer<float> Exposure;
    Texture2D Hdr;
    RWStructuredBuffer<float2> LuminanceGrid;
    RWStructuredBuffer<float2> OffsetGrid;
};
[[vk::binding(0, 3)]] ParameterBlock<LocalExposureBindings> Pass;

[[vk::push_constant]] ConstantBuffer<LocalExposurePushConstants> Push;

static const uint SamplesPerTileSide = 32u;
static const float EvSumScale = 256.0;

groupshared uint SharedEvSums[LocalExposureSlices];
groupshared uint SharedCounts[LocalExposureSlices];

// One group per tile: (sum of EV, samples) of each slice, and of the whole tile in the last slice.
[shader("compute")]
[numthreads(16, 16, 1)]
void BuildLuminanceGrid(uint3 GroupId : SV_GroupID, uint3 ThreadId : SV_GroupThreadID,
                        uint GroupIndex : SV_GroupIndex) {
    if (GroupIndex < LocalExposureSlices) {
        SharedEvSums[GroupIndex] = 0u;
        SharedCounts[GroupIndex] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const float Exposure = Pass.Exposure[0];
    for (uint Sample = 0u; Sample < 4u; ++Sample) {
        const uint2 Offset = ThreadId.xy * 2u + uint2(Sample & 1u, Sample >> 1u);
        const float2 Uv = (float2(GroupId.xy) + (float2(Offset) + 0.5) / float(SamplesPerTileSide)) /
                          float2(LocalExposureGridSize.xy);
        const float Ev = ExposedEv(
            Pass.Hdr.SampleLevel(Pass.LinearClamp, Uv, 0.0).rgb * Exposure);
        const uint Slice = uint(EvToLocalExposureSlice(Ev) + 0.5);
        InterlockedAdd(SharedEvSums[Slice], uint((Ev - LocalExposureMinEv) * EvSumScale));
        InterlockedAdd(SharedCounts[Slice], 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    if (GroupIndex < LocalExposureSlices) {
        const float Count = float(SharedCounts[GroupIndex]);
        Pass.LuminanceGrid[LocalExposureCell(GroupId.xy, GroupIndex)] =
            float2(float(SharedEvSums[GroupIndex]) / EvSumScale + Count * LocalExposureMinEv, Count);
    } else if (GroupIndex == LocalExposureTotalSlice) {
        float2 Total = float2(0.0, 0.0);
        for (uint Slice = 0u; Slice < LocalExposureSlices; ++Slice) {
            const float Count = float(SharedCounts[Slice]);
            Total += float2(float(SharedEvSums[Slice]) / EvSumScale + Count * LocalExposureMinEv, Count);
        }
        Pass.LuminanceGrid[LocalExposureCell(
            GroupId.xy, LocalExposureTotalSlice)] = Total;
    }
}

float2 LoadLuminance(int2 Tile, uint Slice) {
    const int2 Clamped = clamp(Tile, int2(0, 0), int2(LocalExposureGridSize.xy) - 1);
    return Pass.LuminanceGrid[LocalExposureCell(uint2(Clamped), Slice)];
}

// Blurs the grid across tiles and slices, then turns each cell's smooth EV into the EV offset that scales its distance
// from middle grey: (offset * weight, weight).
[shader("compute")]
[numthreads(8, 8, 1)]
void ResolveOffsets(uint3 CellId : SV_DispatchThreadID) {
    if (any(CellId.xy >= LocalExposureGridSize.xy)) {
        return;
    }
    const float Kernel[3] = {6.0 / 16.0, 4.0 / 16.0, 1.0 / 16.0};
    float2 Similar = float2(0.0, 0.0);
    float2 Surroundings = float2(0.0, 0.0);
    for (int Y = -2; Y <= 2; ++Y) {
        for (int X = -2; X <= 2; ++X) {
            const int2 Tile = int2(CellId.xy) + int2(X, Y);
            const float TileWeight = Kernel[abs(X)] * Kernel[abs(Y)];
            Surroundings += LoadLuminance(Tile, LocalExposureTotalSlice) * TileWeight;
            for (int Z = -1; Z <= 1; ++Z) {
                const int Slice = int(CellId.z) + Z;
                if (Slice >= 0 && Slice < int(LocalExposureSlices)) {
                    Similar += LoadLuminance(Tile, uint(Slice)) * (TileWeight * (Z == 0 ? 0.5 : 0.25));
                }
            }
        }
    }

    const float SurroundingsEv = Surroundings.x / max(Surroundings.y, 1e-4);
    const float SimilarEv = Similar.y > 1e-4 ? Similar.x / Similar.y : SurroundingsEv;
    const float BaseEv = lerp(SimilarEv, SurroundingsEv, Push.SurroundingsFraction);

    const float DistanceEv = BaseEv - log2(0.18);
    const float ContrastScale = DistanceEv > 0.0 ? Push.HighlightContrastScale : Push.ShadowContrastScale;
    const float ExposureEv = log2(Pass.Exposure[0]);
    const float OffsetEv = clamp(DistanceEv * (ContrastScale - 1.0), min(Push.MinExposureEv - ExposureEv, 0.0),
                                 max(Push.MaxExposureEv - ExposureEv, 0.0));
    const float Weight = Similar.y + 1e-3;
    Pass.OffsetGrid[LocalExposureCell(CellId.xy, CellId.z)] =
        float2(OffsetEv * Weight, Weight);
}
