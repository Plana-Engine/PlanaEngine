#pragma once

// Shallow water on a grid, run at cook time until a river settles. The scheme is the second-order finite volume one
// of Buttinger-Kreuzhuber et al. 2019 (doi.org/10.1016/j.advwatres.2019.03.010) with the bed treatment of Chen and
// Noelle 2017: water at rest stays at rest, depth never goes negative, and steep ground and dry banks need no special
// case. Water leaves the simulation where the ground ends.

#include <optional>
#include <span>
#include <vector>

#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct WaterTerrain {
    u32 CellCountX = 0;
    u32 CellCountZ = 0;
    f32 CellSizeM = 0.0f;
    core::Vec2 MinXzM{0.0f, 0.0f};
    std::vector<std::optional<f32>> GroundHeightsM;  // along +X, then +Z; empty where there is no ground
};

struct WaterSource {
    core::Vec2 PositionXzM{0.0f, 0.0f};
    f32 RadiusM = 0.0f;
    f32 FlowCubicMPerSec = 0.0f;
};

struct WaterAverageCell {
    f32 DepthM = 0.0f;
    core::Vec2 DischargeXzSquareMPerSec{0.0f, 0.0f};  // depth times velocity
};

class WaterFlowSimulation final {
public:
    // Fails when a source has no ground under it.
    [[nodiscard]] static core::Result<WaterFlowSimulation> Create(
        const WaterTerrain& Terrain,
        std::span<const WaterSource> Sources,
        f32 ManningRoughness,
        core::JobSystem& Jobs
    );

    void FillTo(f32 SurfaceHeightM);

    // Starts from the flow another grid over the same ground arrived at.
    void StartFrom(const WaterTerrain& OtherTerrain, std::span<const WaterAverageCell> OtherCells);

    // The average over the advanced time.
    [[nodiscard]] std::vector<WaterAverageCell> Advance(f64 DurationSec);

    [[nodiscard]] f64 MeasureVolumeCubicM() const;

private:
    struct State {
        f32 Depth = 0.0f;
        f32 DischargeX = 0.0f;
        f32 DischargeZ = 0.0f;
    };
    struct Flow {
        f32 Depth = 0.0f;
        f32 VelocityX = 0.0f;
        f32 VelocityZ = 0.0f;
    };
    struct Sum {
        f64 Depth = 0.0;
        f64 DischargeX = 0.0;
        f64 DischargeZ = 0.0;
    };
    struct FaceFlux {
        f32 Mass = 0.0f;
        f32 MomentumBefore = 0.0f;  // out of the cell on the lower side, with the push of the bed between the cells
        f32 MomentumAfter = 0.0f;  // into the cell on the higher side
        f32 MomentumAlong = 0.0f;
    };
    struct Columns {
        usize Begin = 0;
        usize End = 0;
    };
    struct Kernel;

    WaterFlowSimulation(const WaterTerrain& Terrain, f32 InManningRoughness, core::JobSystem& InJobs);

    // A band of rows one job advances. Its fields cover a few rows more on both sides, counted from FirstIndex.
    struct Strip {
        usize BeginRow = 0;
        usize EndRow = 0;
        usize FirstIndex = 0;
        std::vector<State> Predicted;
        std::vector<State> Corrected;
        std::vector<Flow> Flows;
        std::vector<FaceFlux> FluxesX;  // of the face on the lower X side of each cell
        std::vector<FaceFlux> FluxesZ;
        f32 FastestWave = 0.0f;
    };

    [[nodiscard]] static Columns Join(const Columns& A, const Columns& B) noexcept;
    void WidenReach(usize WetIndex);
    void MakeStrips();
    void MeasureFluxes(std::span<const State> From, usize BeginRow, usize EndRow, Strip& Rows) const;
    void AddStage(
        std::span<const State> From,
        f32 StepSec,
        usize BeginRow,
        usize EndRow,
        Strip& Rows,
        std::span<State> To
    ) const;
    [[nodiscard]] f32 AdvanceStrip(f32 StepSec, f64 AverageWeight, Strip& Rows);
    [[nodiscard]] f32 StepOnce(f32 StepSec, f64 AverageWeight);  // returns the fastest wave, in m/s

    u32 CellCountX;
    u32 CellCountZ;
    usize Stride;  // the grid has a border one cell wide without ground
    f32 CellSizeM;
    core::Vec2 MinXzM;
    f32 HeightOffsetM;
    f32 ManningRoughness;
    core::JobSystem* Jobs;
    std::vector<f32> Ground;
    std::vector<u8> HasGround;
    std::vector<f32> SourceDepthPerSec;
    std::vector<State> Current;
    std::vector<State> Next;
    std::vector<Sum> Sums;
    std::vector<Columns> Reached;  // of each row, what water can have touched by the end of the next step; only grows
    std::vector<Strip> Strips;
    f32 NextStepSec = 0.0f;  // a step of 0 only measures how long the next one may be
};

struct SettledWaterFlow {
    std::vector<WaterAverageCell> Cells;
    f64 SimulatedSec = 0.0;
    f64 FlowChange = 0.0;  // between the last two averages, as a part of the flow
    f64 InflowImbalance = 0.0;  // the part of the inflow that did not leave
};

// Eddies behind rocks may never stop, so the flow counts as settled when its average over twice the time stays the
// same and as much water leaves as comes in.
[[nodiscard]] core::Result<SettledWaterFlow> SettleWaterFlow(
    WaterFlowSimulation& Simulation,
    f64 InflowCubicMPerSec,
    f64 MaxDurationSec
);

}  // namespace plana::cooker
