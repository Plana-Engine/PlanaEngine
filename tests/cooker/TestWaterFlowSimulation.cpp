#if defined(PLANA_HAS_COOKER)

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>

#include "plana/cooker/WaterFlowSimulation.h"
#include "plana/core/JobSystem.h"

using namespace plana;

namespace {

cooker::WaterTerrain MakeTerrain(
    u32 CellCountX,
    u32 CellCountZ,
    f32 CellSizeM,
    const std::function<f32(u32, u32)>& HeightAt
) {
    cooker::WaterTerrain Terrain{.CellCountX = CellCountX, .CellCountZ = CellCountZ, .CellSizeM = CellSizeM};
    for (u32 Z = 0; Z < CellCountZ; ++Z) {
        for (u32 X = 0; X < CellCountX; ++X) {
            Terrain.GroundHeightsM.emplace_back(HeightAt(X, Z));
        }
    }
    return Terrain;
}

// One source per cell across a channel that has walls on both sides, so that the flow is the same over its width.
std::vector<cooker::WaterSource> FeedAcross(const cooker::WaterTerrain& Terrain, u32 Row, f32 FlowSquareMPerSec) {
    std::vector<cooker::WaterSource> Sources;
    for (u32 X = 1; X + 1 < Terrain.CellCountX; ++X) {
        Sources.push_back({
            .PositionXzM = core::Vec2{static_cast<f32>(X) + 0.5f, static_cast<f32>(Row) + 0.5f} * Terrain.CellSizeM,
            .RadiusM = 0.4f * Terrain.CellSizeM,
            .FlowCubicMPerSec = FlowSquareMPerSec * Terrain.CellSizeM,
        });
    }
    return Sources;
}

cooker::WaterTerrain MakeRockyBrook() {
    return MakeTerrain(20, 60, 0.25f, [](u32 X, u32 Z) {
        const bool IsWall = X == 0 || X == 19 || Z == 0;
        const f32 FromRock = std::hypot(static_cast<f32>(X) - 9.0f, static_cast<f32>(Z) - 25.0f);
        const f32 Rock = std::max(0.0f, 1.2f - 0.4f * FromRock);
        const f32 Rough = 0.02f * static_cast<f32>((X * 7 + Z * 13) % 5);
        return IsWall ? 5.0f : 0.01f * static_cast<f32>(60 - Z) + Rock + Rough;
    });
}

bool AreSameBytes(const std::vector<cooker::WaterAverageCell>& A, const std::vector<cooker::WaterAverageCell>& B) {
    return A.size() == B.size() && std::memcmp(A.data(), B.data(), A.size() * sizeof(A[0])) == 0;
}

}  // namespace

TEST_CASE("Water at rest around an island stays at rest", "[cooker][water]") {
    core::JobSystem Jobs;
    Jobs.Initialize();
    const cooker::WaterTerrain Terrain = MakeTerrain(40, 30, 0.25f, [](u32 X, u32 Z) {
        const bool IsWall = X == 0 || Z == 0 || X == 39 || Z == 29;
        const bool IsIsland = std::hypot(static_cast<f32>(X) - 20.0f, static_cast<f32>(Z) - 15.0f) < 4.0f;
        return IsWall ? 5.0f : (IsIsland ? 3.0f : 0.1f * static_cast<f32>((X * 7 + Z * 13) % 9));
    });
    core::Result<cooker::WaterFlowSimulation> Simulation =
        cooker::WaterFlowSimulation::Create(Terrain, {}, 0.03f, Jobs);
    REQUIRE(Simulation);
    Simulation->FillTo(1.5f);
    const f64 VolumeBefore = Simulation->MeasureVolumeCubicM();
    f32 LargestDischarge = 0.0f;
    for (const cooker::WaterAverageCell& Cell : Simulation->Advance(10.0)) {
        LargestDischarge = std::max(LargestDischarge, glm::length(Cell.DischargeXzSquareMPerSec));
    }
    CHECK(LargestDischarge < 1e-4f);
    CHECK(Simulation->MeasureVolumeCubicM() == Catch::Approx(VolumeBefore).epsilon(1e-6));
}

TEST_CASE("A finer grid takes over the water of a coarser one", "[cooker][water]") {
    core::JobSystem Jobs;
    Jobs.Initialize();
    const auto Basin = [](u32 X, u32 Z) {
        return X == 0 || Z == 0 || X == 15 || Z == 11 ? 5.0f : 0.1f * static_cast<f32>((X * 7 + Z * 13) % 9);
    };
    const cooker::WaterTerrain CoarseTerrain = MakeTerrain(16, 12, 0.5f, Basin);
    const cooker::WaterTerrain FineTerrain = MakeTerrain(32, 24, 0.25f, [&](u32 X, u32 Z) {
        return Basin(X / 2u, Z / 2u);
    });
    core::Result<cooker::WaterFlowSimulation> Coarse =
        cooker::WaterFlowSimulation::Create(CoarseTerrain, {}, 0.03f, Jobs);
    core::Result<cooker::WaterFlowSimulation> Fine = cooker::WaterFlowSimulation::Create(FineTerrain, {}, 0.03f, Jobs);
    REQUIRE(Coarse);
    REQUIRE(Fine);
    Coarse->FillTo(1.5f);
    const std::vector<cooker::WaterAverageCell> Lake = Coarse->Advance(1.0);
    Fine->StartFrom(CoarseTerrain, Lake);
    CHECK(Fine->MeasureVolumeCubicM() == Catch::Approx(Coarse->MeasureVolumeCubicM()).epsilon(1e-4));

    f32 LargestDischarge = 0.0f;
    for (const cooker::WaterAverageCell& Cell : Fine->Advance(5.0)) {
        LargestDischarge = std::max(LargestDischarge, glm::length(Cell.DischargeXzSquareMPerSec));
    }
    CHECK(LargestDischarge < 1e-3f);
}

TEST_CASE("Water on an even slope settles at the depth Manning's formula gives", "[cooker][water]") {
    core::JobSystem Jobs;
    Jobs.Initialize();
    constexpr f32 Roughness = 0.03f;
    constexpr f32 FlowSquareMPerSec = 0.5f;
    for (const f32 Slope : {0.05f, 0.7f}) {
        CAPTURE(Slope);
        const cooker::WaterTerrain Terrain = MakeTerrain(8, 100, 0.25f, [Slope](u32 X, u32 Z) {
            return X == 0 || X == 7 || Z == 0 ? 200.0f : static_cast<f32>(100 - Z) * 0.25f * Slope;
        });
        core::Result<cooker::WaterFlowSimulation> Simulation =
            cooker::WaterFlowSimulation::Create(Terrain, FeedAcross(Terrain, 1, FlowSquareMPerSec), Roughness, Jobs);
        REQUIRE(Simulation);
        const core::Result<cooker::SettledWaterFlow> Settled =
            cooker::SettleWaterFlow(*Simulation, static_cast<f64>(FlowSquareMPerSec * 0.25f * 6.0f), 2000.0);
        REQUIRE(Settled);
        const cooker::WaterAverageCell& Middle = Settled->Cells[60 * 8 + 4];
        CHECK(
            Middle.DepthM ==
            Catch::Approx(std::pow(Roughness * FlowSquareMPerSec / std::sqrt(Slope), 0.6f)).epsilon(0.01)
        );
        CHECK(Middle.DischargeXzSquareMPerSec.y == Catch::Approx(FlowSquareMPerSec).epsilon(0.02));
        CHECK(std::abs(Middle.DischargeXzSquareMPerSec.x) < 1e-3f);
    }
}

TEST_CASE("Water backs up in front of a sill as high as the energy balance says", "[cooker][water]") {
    core::JobSystem Jobs;
    Jobs.Initialize();
    constexpr f32 CellSizeM = 0.2f;
    constexpr f32 FlowSquareMPerSec = 1.53f;
    const cooker::WaterTerrain Terrain = MakeTerrain(5, 125, CellSizeM, [](u32 X, u32 Z) {
        const f32 FromCrest = (static_cast<f32>(Z) + 0.5f) * CellSizeM - 10.0f;
        return X == 0 || X == 4 || Z == 0 ? 20.0f : std::max(0.0f, 0.2f - 0.05f * FromCrest * FromCrest);
    });
    core::Result<cooker::WaterFlowSimulation> Simulation =
        cooker::WaterFlowSimulation::Create(Terrain, FeedAcross(Terrain, 5, FlowSquareMPerSec), 0.0f, Jobs);
    REQUIRE(Simulation);
    const core::Result<cooker::SettledWaterFlow> Settled =
        cooker::SettleWaterFlow(*Simulation, static_cast<f64>(FlowSquareMPerSec * CellSizeM * 3.0f), 4000.0);
    REQUIRE(Settled);
    // Critical flow over a 0.2 m crest without friction (SWASHES, transcritical flow without shock).
    CHECK(Settled->Cells[25 * 5 + 2].DepthM == Catch::Approx(1.0144f).epsilon(0.005));
}

TEST_CASE("The same river gives the same bytes on any number of workers", "[cooker][water]") {
    const cooker::WaterTerrain Terrain = MakeRockyBrook();
    std::vector<std::vector<cooker::WaterAverageCell>> Runs;
    for (const u32 Workers : {1u, 3u, 3u}) {
        core::JobSystem Jobs;
        Jobs.Initialize(Workers);
        core::Result<cooker::WaterFlowSimulation> Simulation =
            cooker::WaterFlowSimulation::Create(Terrain, FeedAcross(Terrain, 2, 0.3f), 0.04f, Jobs);
        REQUIRE(Simulation);
        Runs.push_back(Simulation->Advance(20.0));
    }
    CHECK(Runs[0][40 * 20 + 9].DischargeXzSquareMPerSec.y > 0.0f);
    CHECK(AreSameBytes(Runs[0], Runs[1]));
    CHECK(AreSameBytes(Runs[1], Runs[2]));
}

TEST_CASE("Water that cannot leave or has no ground under it is refused", "[cooker][water]") {
    core::JobSystem Jobs;
    Jobs.Initialize();
    const cooker::WaterTerrain Basin = MakeTerrain(12, 12, 0.5f, [](u32 X, u32 Z) {
        return X == 0 || Z == 0 || X == 11 || Z == 11 ? 1000.0f : 0.0f;
    });
    const cooker::WaterSource Inside{.PositionXzM = {3.0f, 3.0f}, .RadiusM = 1.0f, .FlowCubicMPerSec = 0.5f};
    core::Result<cooker::WaterFlowSimulation> Simulation =
        cooker::WaterFlowSimulation::Create(Basin, {&Inside, 1u}, 0.03f, Jobs);
    REQUIRE(Simulation);
    CHECK_FALSE(cooker::SettleWaterFlow(*Simulation, 0.5, 60.0));

    const cooker::WaterSource Outside{.PositionXzM = {30.0f, 3.0f}, .RadiusM = 1.0f, .FlowCubicMPerSec = 0.5f};
    CHECK_FALSE(cooker::WaterFlowSimulation::Create(Basin, {&Outside, 1u}, 0.03f, Jobs));
}

#endif
