#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "plana/water/SeaWaves.h"
#include "plana/water/WaterComponents.h"

namespace {

using namespace plana;
using Catch::Approx;

water::SeaSurface SurfaceAt(const water::SeaWaves& Waves, f64 TimeSec) {
    water::SeaSurface Surface;
    for (usize Patch = 0; Patch < water::SeaSurface::PatchCount; ++Patch) {
        Surface.Patches[Patch] = Waves.Simulate(Patch, TimeSec);
    }
    return Surface;
}

f64 WaveHeightM(const water::SeaSurface& Surface) {
    f64 Variance = 0.0;
    for (const water::SeaWavePatch& Patch : Surface.Patches) {
        f64 Sum = 0.0;
        for (const water::SeaPoint& Point : Patch.Points) {
            Sum += static_cast<f64>(Point.OffsetM.y * Point.OffsetM.y);
        }
        Variance += Sum / static_cast<f64>(Patch.Points.size());
    }
    return 4.0 * std::sqrt(Variance);
}

}  // namespace

TEST_CASE("Wind over a long way raises waves as high as measured at sea", "[water]") {
    // JONSWAP measured 0.0016 * sqrt(g * fetch) * wind / g for the height of the waves.
    const water::SeaComponent Breeze{.DepthM = 200.0f, .WindSpeedMps = 6.0f, .FetchM = 20000.0f};
    const f64 ExpectedM = 0.0016 * std::sqrt(9.81 * 20000.0) * 6.0 / 9.81;
    CHECK(WaveHeightM(SurfaceAt(water::SeaWaves(Breeze), 0.0)) == Approx(ExpectedM).epsilon(0.25));

    const water::SeaComponent Gale{.DepthM = 200.0f, .WindSpeedMps = 12.0f, .FetchM = 20000.0f};
    CHECK(WaveHeightM(SurfaceAt(water::SeaWaves(Gale), 0.0)) > ExpectedM * 1.5);
}

TEST_CASE("The sea is the same whenever the same moment is asked for", "[water]") {
    const water::SeaWaves Waves{water::SeaComponent{}};
    const water::SeaPoint First = SurfaceAt(Waves, 1234.5).FindAt({17.0, -203.0});
    CHECK(SurfaceAt(Waves, 3.0).FindAt({17.0, -203.0}).OffsetM != First.OffsetM);
    const water::SeaPoint Again = SurfaceAt(water::SeaWaves{water::SeaComponent{}}, 1234.5).FindAt({17.0, -203.0});
    CHECK(First.OffsetM == Again.OffsetM);
    CHECK(First.VelocityMps == Again.VelocityMps);
}

TEST_CASE("Slope and velocity of the sea belong to the surface that moves", "[water]") {
    const water::SeaWaves Waves{water::SeaComponent{}};
    constexpr f64 TimeSec = 20.0;
    constexpr f64 StepSec = 0.01;
    // Long waves only: the short ones are too steep for a difference over whole cells.
    const water::SeaWavePatch Before = Waves.Simulate(0, TimeSec - StepSec);
    const water::SeaWavePatch Now = Waves.Simulate(0, TimeSec);
    const water::SeaWavePatch After = Waves.Simulate(0, TimeSec + StepSec);
    for (const usize Cell : {usize{0}, usize{5000}, usize{12345}}) {
        const core::Vec3 Moved = (After.Points[Cell].OffsetM - Before.Points[Cell].OffsetM) / (2.0f * 0.01f);
        CHECK(glm::length(Now.Points[Cell].VelocityMps - Moved) < 0.01f);
    }

    const water::SeaSurface Surface{
        .Patches = {
            Now,
            {.SizeM = 1.0f, .Points = std::vector<water::SeaPoint>(16384)},
            {.SizeM = 1.0f, .Points = std::vector<water::SeaPoint>(16384)}
        }
    };
    constexpr f64 ReachM = 0.7;
    f64 LargestError = 0.0;
    for (u32 Place = 0; Place < 12u; ++Place) {
        const f64 X = 9.0 * static_cast<f64>(Place);
        const f32 Left = Surface.FindAt({X - ReachM, 40.0}).OffsetM.y;
        const f32 Right = Surface.FindAt({X + ReachM, 40.0}).OffsetM.y;
        const f64 Climb = static_cast<f64>(Right - Left) / (2.0 * ReachM);
        LargestError = std::max(LargestError, std::abs(Climb - static_cast<f64>(Surface.FindAt({X, 40.0}).Slope.x)));
    }
    CHECK(LargestError < 0.06);
}

TEST_CASE("Folded crests leave foam that fades", "[water]") {
    water::SeaWavePatch Crest{.SizeM = 1.0f, .Points = {{.Fold = 0.4f}, {.Fold = 1.0f}}};
    Crest.AddFoam(nullptr, 0.0f);
    CHECK(Crest.Points[0].Foam == 1.0f);
    CHECK(Crest.Points[1].Foam == 0.0f);

    water::SeaWavePatch Later{.SizeM = 1.0f, .Points = {{.Fold = 1.0f}, {.Fold = 1.0f}}};
    Later.AddFoam(&Crest, 1.0f);
    CHECK(Later.Points[0].Foam > 0.3f);
    CHECK(Later.Points[0].Foam < 0.9f);
    CHECK(Later.Points[1].Foam == 0.0f);
}
