#include "plana/water/ShoreWaves.h"

#include <algorithm>
#include <cmath>

namespace plana::water {

namespace {

constexpr f32 GravityMps2 = 9.81f;
constexpr f32 SheetDepthM = 0.6f;  // where the water that runs up the beach is lost under the waves
constexpr f32 AshoreMarginM = 0.6f;  // a little past the shore, where arrival times no longer change fast

[[nodiscard]] u32 Scramble(u32 Value) {
    const u32 Word = ((Value >> ((Value >> 28u) + 4u)) ^ Value) * 277803737u;
    return (Word >> 22u) ^ Word;
}

[[nodiscard]] f32 Random01(u32 A, u32 B, u32 C) {
    const u32 Mixed = Scramble(Scramble((Scramble((A * 747796405u) + 2891336453u) + B) * 747796405u + 2891336453u + C));
    return static_cast<f32>(Mixed >> 8u) / 16777216.0f;
}

// Smooth random values, 0 to 1, that differ from wave to wave.
[[nodiscard]] f32 Unevenness(const core::Vec2& PlaceM, f32 SizeM, i32 Wave, u32 Kind) {
    const core::Vec2 At = PlaceM / SizeM;
    const core::Vec2 Corner = glm::floor(At);
    const core::Vec2 Within = At - Corner;
    const core::Vec2 Blend = Within * Within * (3.0f - 2.0f * Within);
    const u32 X = static_cast<u32>(static_cast<i32>(Corner.x));
    const u32 Z = static_cast<u32>(static_cast<i32>(Corner.y));
    const u32 Seed = (static_cast<u32>(Wave) * 8u) + Kind;
    return std::lerp(
        std::lerp(Random01(X, Z, Seed), Random01(X + 1u, Z, Seed), Blend.x),
        std::lerp(Random01(X, Z + 1u, Seed), Random01(X + 1u, Z + 1u, Seed), Blend.x),
        Blend.y
    );
}

}  // namespace

f32 ShoreWater::SurfaceHeightM(f32 WindWavesM) const {
    const f32 WavesM = WindWavesM + HeightM;
    if (DepthM >= SheetDepthM) {
        return WavesM;
    }
    constexpr f32 BlendM = 0.05f;
    const f32 Overlap = std::max(BlendM - std::abs(WavesM - SheetHeightM), 0.0f) / BlendM;
    return std::max(WavesM, SheetHeightM) + (0.25f * BlendM * Overlap * Overlap);
}

core::Vec3 WindWavesLeft(f32 DepthM) {
    return glm::smoothstep(core::Vec3{1.0f, 0.4f, 0.02f}, core::Vec3{7.0f, 3.5f, 0.35f}, core::Vec3{DepthM});
}

std::optional<ShoreWater> FindShoreWater(
    const asset::SeaShoreMap& Beach,
    const ShoreWaveTrain& Waves,
    const core::Vec2& PlaceM,
    f32 SeaLevelM,
    f64 TimeSec
) {
    const std::optional<asset::SeaShoreSample> Sample = asset::SampleSeaShore(Beach, PlaceM, SeaLevelM);
    if (!Sample) {
        return std::nullopt;
    }
    ShoreWater Out{
        .DepthM = SeaLevelM - Sample->GroundHeightM,
        .SheetHeightM = -1000.0f,
        .BehindEdgeM = -1000.0f,
    };
    const f32 RiseDepthM = 13.0f * Waves.HeightM;
    const core::Vec2 Arrives{Sample->Arrival.TravelX, Sample->Arrival.TravelZ};
    const f32 Strength = glm::length(Arrives);
    const f32 Slope = Sample->Arrival.BeachSlope;
    if (Out.DepthM >= RiseDepthM || Slope <= 0.0f || Strength <= 0.0f) {
        return Out;
    }
    Out.TravelXz = Arrives / Strength;
    const f32 WetDepthM = std::max(Out.DepthM, 0.0f);
    const f32 Pace = Waves.PeriodSec / 6.8f;  // the shape below was tuned for waves this many seconds apart
    const f64 WavesBefore = std::floor(TimeSec / static_cast<f64>(Waves.PeriodSec));
    const i32 WaveNumber = static_cast<i32>(WavesBefore);
    const f32 SincePassedSec =
        static_cast<f32>(TimeSec - (WavesBefore * static_cast<f64>(Waves.PeriodSec))) - Sample->Arrival.TimeSec;
    const bool SheetIsNear = Out.DepthM < SheetDepthM;
    // The run up starts when the wave gets to the shore in front of this place.
    f32 SinceAshoreSec = SincePassedSec;
    if (SheetIsNear && WetDepthM > 0.0f) {
        const core::Vec2 AshoreM = PlaceM + Out.TravelXz * ((WetDepthM / Slope) + AshoreMarginM);
        if (const std::optional<asset::SeaShoreSample> Ashore = asset::SampleSeaShore(Beach, AshoreM, SeaLevelM)) {
            SinceAshoreSec += Sample->Arrival.TimeSec - Ashore->Arrival.TimeSec;
        }
    }
    const i32 Latest = static_cast<i32>(std::floor(SincePassedSec / Waves.PeriodSec));
    const i32 LatestAshore = static_cast<i32>(std::floor(SinceAshoreSec / Waves.PeriodSec));
    for (i32 Wave = SheetIsNear ? LatestAshore - 3 : Latest - 1; Wave <= Latest + 2; ++Wave) {
        const i32 Number = WaveNumber + Wave;
        const f32 Rough = Unevenness(PlaceM, 14.0f, Number, 0u);
        const f32 Fine = Unevenness(PlaceM, 4.5f, Number, 1u);
        const f32 HeightM = Waves.HeightM * Strength * (0.75f + (0.5f * Random01(static_cast<u32>(Number), 0u, 2u))) *
            (0.55f + (0.9f * Rough));
        const f32 LateSec = Pace *
            ((1.3f * (Unevenness(PlaceM, 19.0f, Number, 3u) - 0.5f)) + (0.35f * (Fine - 0.5f)) +
             (0.8f * (Random01(static_cast<u32>(Number), 0u, 5u) - 0.5f)));
        const f32 WaveSec = (static_cast<f32>(Wave) * Waves.PeriodSec) + LateSec;
        if (Wave >= Latest - 1) {
            const f32 Since = SincePassedSec - WaveSec;
            const f32 BreakDepthM = HeightM / 0.62f * (0.85f + (0.4f * Fine));
            const f32 Risen = std::min(HeightM * std::pow(std::max(WetDepthM, 0.3f), -0.2f), 0.62f * WetDepthM) *
                (1.0f - glm::smoothstep(0.3f * RiseDepthM, RiseDepthM, WetDepthM));
            const f32 Steep = 1.0f - glm::smoothstep(0.9f * BreakDepthM, 3.2f * BreakDepthM, WetDepthM);
            const f32 LengthSec =
                Pace * (Since < 0.0f ? std::lerp(0.95f, 0.13f, Steep) : std::lerp(1.1f, 0.85f, Steep));
            const f32 Sech = 1.0f / std::cosh(std::min(1.6f * std::abs(Since) / LengthSec, 20.0f));
            Out.HeightM += Risen * Sech * Sech;
            const f32 Broken = 1.0f - glm::smoothstep(0.72f * BreakDepthM, 1.12f * BreakDepthM, WetDepthM);
            const f32 FromFront = Since / 0.2f;
            Out.Breaking = std::max(
                Out.Breaking,
                Broken * glm::smoothstep(0.12f, 0.45f, Risen) * std::exp(-FromFront * FromFront)
            );
        }
        // The water that runs up the beach is thrown up it like a stone, and gravity pulls it back.
        const f32 Ran = SinceAshoreSec - WaveSec + 0.25f;
        if (SheetIsNear && Ran > 0.0f) {
            const f32 StartMps =
                1.04f * std::sqrt(GravityMps2 * HeightM) * (0.88f + (0.24f * Unevenness(PlaceM, 2.3f, Number, 4u)));
            Out.RunUpM = std::max(Out.RunUpM, (StartMps * Ran) - (0.5f * 0.82f * GravityMps2 * Slope * Ran * Ran));
        }
    }
    Out.HeightM = std::min(Out.HeightM, 0.8f * WetDepthM);
    if (SheetIsNear) {
        Out.BehindEdgeM = Out.RunUpM + (Out.DepthM / Slope);
        Out.SheetHeightM = -Out.DepthM +
            (0.3f * Slope * std::max(Out.BehindEdgeM, 0.0f) * glm::smoothstep(0.0f, 0.5f, Out.BehindEdgeM));
    }
    return Out;
}

}  // namespace plana::water
