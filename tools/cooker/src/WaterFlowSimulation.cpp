#include "plana/cooker/WaterFlowSimulation.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace plana::cooker {

namespace {

constexpr f32 GravityMps2 = 9.81f;
constexpr f32 DryDepthM = 1e-4f;
constexpr f32 CourantNumber = 0.25f;  // the largest that keeps depth from going negative on a 2D grid
constexpr f32 MaxStepSec = 0.05f;
constexpr f32 MinmodSharpness = 1.3f;
constexpr usize ReachPerStage = 2;  // a stage changes a cell by what is within two cells of it
constexpr usize ReachPerStep = 2u * ReachPerStage;
constexpr u32 MinRowsPerStrip = 8;

constexpr f64 FirstAverageSec = 10.0;
constexpr f64 SettledFlowChange = 0.02;
constexpr f64 SettledInflowImbalance = 0.01;

struct CellColumn {
    f32 Ground = 0.0f;
    f32 Depth = 0.0f;
    f32 VelocityAcross = 0.0f;  // through the faces being measured
    f32 VelocityAlong = 0.0f;
    bool HasGround = false;

    [[nodiscard]] f32 Surface() const noexcept {
        return Ground + Depth;
    }
};

struct FaceSide {
    f32 Surface = 0.0f;
    f32 Depth = 0.0f;
    f32 VelocityAcross = 0.0f;
    f32 VelocityAlong = 0.0f;
};

struct CellSides {
    CellColumn Center;
    FaceSide Low;
    FaceSide High;
};

f32 LimitedSlope(f32 Before, f32 Center, f32 After) noexcept {
    const f32 Backward = MinmodSharpness * (Center - Before);
    const f32 Forward = MinmodSharpness * (After - Center);
    const f32 Central = 0.5f * (After - Before);
    const f32 SmallerSide = std::min(std::abs(Backward), std::abs(Forward));
    const f32 Smallest = std::min(SmallerSide, std::abs(Central));
    return Backward * Forward > 0.0f ? std::copysign(Smallest, Central) : 0.0f;
}

CellSides FlatSides(const CellColumn& Center) noexcept {
    const FaceSide Flat{
        .Surface = Center.Surface(),
        .Depth = Center.Depth,
        .VelocityAcross = Center.VelocityAcross,
        .VelocityAlong = Center.VelocityAlong,
    };
    return CellSides{.Center = Center, .Low = Flat, .High = Flat};
}

CellSides MeasureSides(const CellColumn& Before, const CellColumn& Center, const CellColumn& After) noexcept {
    CellSides Sides = FlatSides(Center);
    if (Before.Depth <= DryDepthM || Center.Depth <= DryDepthM || After.Depth <= DryDepthM) {
        return Sides;
    }
    const f32 HalfDepth = 0.5f * LimitedSlope(Before.Depth, Center.Depth, After.Depth);
    f32 HalfSurface = 0.5f * LimitedSlope(Before.Surface(), Center.Surface(), After.Surface());
    Sides.Low.Depth = Center.Depth - HalfDepth;
    Sides.High.Depth = Center.Depth + HalfDepth;

    const f32 LowBed = Center.Surface() - HalfSurface - Sides.Low.Depth;
    const f32 HighBed = Center.Surface() + HalfSurface - Sides.High.Depth;
    const f32 HalfBed = 0.5f * LimitedSlope(Before.Ground, Center.Ground, After.Ground);
    if ((LowBed > Before.Surface() || HighBed > After.Surface()) && std::abs(HalfSurface) > std::abs(HalfBed)) {
        HalfSurface = HalfDepth + HalfBed;
    }
    Sides.Low.Surface = Center.Surface() - HalfSurface;
    Sides.High.Surface = Center.Surface() + HalfSurface;

    // Weighted by the depth on the other side, so that the two sides together keep the cell's discharge.
    const f32 LowWeight = Sides.High.Depth / Center.Depth;
    const f32 HighWeight = Sides.Low.Depth / Center.Depth;
    const f32 HalfAcross = 0.5f * LimitedSlope(Before.VelocityAcross, Center.VelocityAcross, After.VelocityAcross);
    const f32 HalfAlong = 0.5f * LimitedSlope(Before.VelocityAlong, Center.VelocityAlong, After.VelocityAlong);
    Sides.Low.VelocityAcross = Center.VelocityAcross - LowWeight * HalfAcross;
    Sides.High.VelocityAcross = Center.VelocityAcross + HighWeight * HalfAcross;
    Sides.Low.VelocityAlong = Center.VelocityAlong - LowWeight * HalfAlong;
    Sides.High.VelocityAlong = Center.VelocityAlong + HighWeight * HalfAlong;
    return Sides;
}

// Ground ends beyond this cell: water runs over the edge onto a dry floor at the same height.
CellSides DryFloorBeside(const CellSides& Edge) noexcept {
    const FaceSide Dry{.Surface = Edge.Center.Ground};
    return CellSides{.Center = CellColumn{.Ground = Edge.Center.Ground}, .Low = Dry, .High = Dry};
}

}  // namespace

struct WaterFlowSimulation::Kernel {
    template <bool AcrossX>
    static CellColumn Column(const WaterFlowSimulation& Self, const Strip& Rows, usize Index) noexcept {
        const Flow& Cell = Rows.Flows[Index - Rows.FirstIndex];
        return CellColumn{
            .Ground = Self.Ground[Index],
            .Depth = Cell.Depth,
            .VelocityAcross = AcrossX ? Cell.VelocityX : Cell.VelocityZ,
            .VelocityAlong = AcrossX ? Cell.VelocityZ : Cell.VelocityX,
            .HasGround = Self.HasGround[Index] != 0u,
        };
    }

    // Requires a cell inside the border.
    template <bool AcrossX>
    static CellSides Sides(const WaterFlowSimulation& Self, const Strip& Rows, usize Index) noexcept {
        const usize Next = AcrossX ? 1u : Self.Stride;
        const CellColumn Center = Column<AcrossX>(Self, Rows, Index);
        if (Center.Depth <= DryDepthM) {
            return FlatSides(Center);
        }
        const CellColumn Before = Column<AcrossX>(Self, Rows, Index - Next);
        const CellColumn After = Column<AcrossX>(Self, Rows, Index + Next);
        return MeasureSides(Before, Center, After);
    }

    static FaceFlux Flux(const CellSides& BeforeCell, const CellSides& AfterCell) noexcept {
        if (BeforeCell.Center.Depth <= 0.0f && AfterCell.Center.Depth <= 0.0f) {
            return {};
        }
        if (!BeforeCell.Center.HasGround) {
            return FluxOverGround(DryFloorBeside(AfterCell), AfterCell);
        }
        if (!AfterCell.Center.HasGround) {
            return FluxOverGround(BeforeCell, DryFloorBeside(BeforeCell));
        }
        return FluxOverGround(BeforeCell, AfterCell);
    }

    static FaceFlux FluxOverGround(const CellSides& BeforeCell, const CellSides& AfterCell) noexcept {
        const FaceSide& Before = BeforeCell.High;
        const FaceSide& After = AfterCell.Low;
        const f32 LowerSurface = std::min(Before.Surface, After.Surface);
        const f32 Bed = std::min(std::max(Before.Surface - Before.Depth, After.Surface - After.Depth), LowerSurface);
        const f32 DepthBefore = std::clamp(Before.Surface - Bed, 0.0f, Before.Depth);
        const f32 DepthAfter = std::clamp(After.Surface - Bed, 0.0f, After.Depth);
        const f32 WaveBefore = std::sqrt(GravityMps2 * DepthBefore);
        const f32 WaveAfter = std::sqrt(GravityMps2 * DepthAfter);
        const f32 Fastest = std::max({Before.VelocityAcross + WaveBefore, After.VelocityAcross + WaveAfter, 0.0f});
        const f32 Slowest = std::min({Before.VelocityAcross - WaveBefore, After.VelocityAcross - WaveAfter, 0.0f});
        const f32 Spread = Fastest - Slowest;

        FaceFlux Flux{};
        f32 Momentum = 0.0f;
        if (Spread > 0.0f) {
            const f32 DischargeBefore = DepthBefore * Before.VelocityAcross;
            const f32 DischargeAfter = DepthAfter * After.VelocityAcross;
            const f32 MomentumBefore =
                DischargeBefore * Before.VelocityAcross + 0.5f * GravityMps2 * DepthBefore * DepthBefore;
            const f32 MomentumAfter =
                DischargeAfter * After.VelocityAcross + 0.5f * GravityMps2 * DepthAfter * DepthAfter;
            const f32 Mixing = Fastest * Slowest;
            Flux.Mass =
                (Fastest * DischargeBefore - Slowest * DischargeAfter + Mixing * (DepthAfter - DepthBefore)) / Spread;
            Momentum =
                (Fastest * MomentumBefore - Slowest * MomentumAfter + Mixing * (DischargeAfter - DischargeBefore)) /
                Spread;
        }
        // Carried by the water that crosses, not mixed by the waves: mixing would blur the edge of an eddy.
        Flux.MomentumAlong = Flux.Mass * (Flux.Mass >= 0.0f ? Before.VelocityAlong : After.VelocityAlong);

        const auto BedPush = [Bed](const CellColumn& Cell, f32 DepthAtFace) noexcept {
            return 0.5f * GravityMps2 * (Cell.Depth + DepthAtFace) * (Bed - Cell.Ground);
        };
        Flux.MomentumBefore = Momentum + BedPush(BeforeCell.Center, DepthBefore);
        Flux.MomentumAfter = Momentum + BedPush(AfterCell.Center, DepthAfter);
        return Flux;
    }
};

WaterFlowSimulation::WaterFlowSimulation(const WaterTerrain& Terrain, f32 InManningRoughness, core::JobSystem& InJobs)
    : CellCountX(Terrain.CellCountX)
    , CellCountZ(Terrain.CellCountZ)
    , Stride(static_cast<usize>(Terrain.CellCountX) + 2u)
    , CellSizeM(Terrain.CellSizeM)
    , MinXzM(Terrain.MinXzM)
    , HeightOffsetM(std::numeric_limits<f32>::max())
    , ManningRoughness(InManningRoughness)
    , Jobs(&InJobs) {
    // Heights count from the lowest ground, where f32 is finest.
    for (const std::optional<f32>& Height : Terrain.GroundHeightsM) {
        HeightOffsetM = std::min(HeightOffsetM, Height.value_or(HeightOffsetM));
    }
    const usize CellCount = Stride * (static_cast<usize>(CellCountZ) + 2u);
    Ground.resize(CellCount);
    HasGround.resize(CellCount);
    SourceDepthPerSec.resize(CellCount);
    Current.resize(CellCount);
    Next.resize(CellCount);
    Sums.resize(CellCount);
    Reached.resize(static_cast<usize>(CellCountZ) + 2u);
    MakeStrips();
    for (usize Z = 0; Z < CellCountZ; ++Z) {
        for (usize X = 0; X < CellCountX; ++X) {
            const std::optional<f32>& Height = Terrain.GroundHeightsM[Z * CellCountX + X];
            const usize Index = (Z + 1u) * Stride + X + 1u;
            HasGround[Index] = Height.has_value() ? 1u : 0u;
            Ground[Index] = Height.value_or(HeightOffsetM) - HeightOffsetM;
        }
    }
}

core::Result<WaterFlowSimulation> WaterFlowSimulation::Create(
    const WaterTerrain& Terrain,
    std::span<const WaterSource> Sources,
    f32 ManningRoughness,
    core::JobSystem& Jobs
) {
    WaterFlowSimulation Simulation(Terrain, ManningRoughness, Jobs);
    for (const WaterSource& Source : Sources) {
        std::vector<usize> Cells;
        for (usize Z = 0; Z < Terrain.CellCountZ; ++Z) {
            for (usize X = 0; X < Terrain.CellCountX; ++X) {
                const core::Vec2 CenterXz =
                    Terrain.MinXzM + (core::Vec2{static_cast<f32>(X), static_cast<f32>(Z)} + 0.5f) * Terrain.CellSizeM;
                const usize Index = (Z + 1u) * Simulation.Stride + X + 1u;
                if (Simulation.HasGround[Index] != 0u &&
                    glm::distance(CenterXz, Source.PositionXzM) <= Source.RadiusM) {
                    Cells.push_back(Index);
                }
            }
        }
        if (Cells.empty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "the water source at [{}, {}] covers no ground; move it or make its radius at least a cell",
                    Source.PositionXzM.x,
                    Source.PositionXzM.y
                )
            );
        }
        const f32 AreaM2 = static_cast<f32>(Cells.size()) * Terrain.CellSizeM * Terrain.CellSizeM;
        for (const usize Index : Cells) {
            Simulation.SourceDepthPerSec[Index] += Source.FlowCubicMPerSec / AreaM2;
            Simulation.WidenReach(Index);
        }
    }
    return Simulation;
}

void WaterFlowSimulation::FillTo(f32 SurfaceHeightM) {
    for (usize Index = 0; Index < Current.size(); ++Index) {
        if (HasGround[Index] != 0u) {
            Current[Index] = State{.Depth = std::max(SurfaceHeightM - HeightOffsetM - Ground[Index], 0.0f)};
            WidenReach(Index);
        }
    }
    NextStepSec = 0.0f;
}

void WaterFlowSimulation::StartFrom(const WaterTerrain& OtherTerrain, std::span<const WaterAverageCell> OtherCells) {
    const core::Vec2 OtherLast{
        static_cast<f32>(OtherTerrain.CellCountX - 1u),
        static_cast<f32>(OtherTerrain.CellCountZ - 1u),
    };
    for (usize Z = 0; Z < CellCountZ; ++Z) {
        for (usize X = 0; X < CellCountX; ++X) {
            const core::Vec2 CenterXzM =
                MinXzM + (core::Vec2{static_cast<f32>(X), static_cast<f32>(Z)} + 0.5f) * CellSizeM;
            const core::Vec2 OtherCell = glm::clamp(
                glm::floor((CenterXzM - OtherTerrain.MinXzM) / OtherTerrain.CellSizeM),
                core::Vec2{0.0f},
                OtherLast
            );
            const usize Other =
                static_cast<usize>(OtherCell.y) * OtherTerrain.CellCountX + static_cast<usize>(OtherCell.x);
            const usize Index = (Z + 1u) * Stride + X + 1u;
            const WaterAverageCell& Water = OtherCells[Other];
            Current[Index] = State{};
            if (HasGround[Index] == 0u || Water.DepthM <= DryDepthM) {
                continue;
            }
            const f32 SurfaceHeightM = OtherTerrain.GroundHeightsM[Other].value_or(0.0f) + Water.DepthM;
            const f32 DepthM = std::max(SurfaceHeightM - HeightOffsetM - Ground[Index], 0.0f);
            const core::Vec2 DischargeXz = Water.DischargeXzSquareMPerSec * (DepthM / Water.DepthM);
            Current[Index] = State{.Depth = DepthM, .DischargeX = DischargeXz.x, .DischargeZ = DischargeXz.y};
            WidenReach(Index);
        }
    }
    NextStepSec = 0.0f;
}

f64 WaterFlowSimulation::MeasureVolumeCubicM() const {
    f64 DepthSum = 0.0;
    for (const State& Cell : Current) {
        DepthSum += static_cast<f64>(Cell.Depth);
    }
    return DepthSum * static_cast<f64>(CellSizeM) * static_cast<f64>(CellSizeM);
}

WaterFlowSimulation::Columns WaterFlowSimulation::Join(const Columns& A, const Columns& B) noexcept {
    if (A.Begin == A.End || B.Begin == B.End) {
        return A.Begin == A.End ? B : A;
    }
    return Columns{.Begin = std::min(A.Begin, B.Begin), .End = std::max(A.End, B.End)};
}

void WaterFlowSimulation::WidenReach(usize WetIndex) {
    const usize WetRow = WetIndex / Stride;
    const usize WetColumn = WetIndex % Stride;
    const usize FirstRow = WetRow > ReachPerStep ? WetRow - ReachPerStep : 0u;
    const usize LastRow = std::min(WetRow + ReachPerStep, static_cast<usize>(CellCountZ) + 1u);
    for (usize Row = FirstRow; Row <= LastRow; ++Row) {
        Reached[Row] = Join(
            Reached[Row],
            Columns{
                .Begin = WetColumn > ReachPerStep ? WetColumn - ReachPerStep : 1u,
                .End = std::min(WetColumn + ReachPerStep, static_cast<usize>(CellCountX)) + 1u,
            }
        );
    }
}

void WaterFlowSimulation::MakeStrips() {
    const u32 StripCount = std::clamp(CellCountZ / MinRowsPerStrip, 1u, 4u * (Jobs->GetWorkerCount() + 1u));
    for (u32 Index = 0; Index < StripCount; ++Index) {
        Strip Rows{};
        Rows.BeginRow = 1u + static_cast<usize>(CellCountZ) * Index / StripCount;
        Rows.EndRow = 1u + static_cast<usize>(CellCountZ) * (Index + 1u) / StripCount;
        const usize FirstRow = Rows.BeginRow > ReachPerStep ? Rows.BeginRow - ReachPerStep : 0u;
        const usize LastRow = std::min(Rows.EndRow + ReachPerStep, static_cast<usize>(CellCountZ) + 2u);
        Rows.FirstIndex = FirstRow * Stride;
        const usize Size = (LastRow - FirstRow) * Stride;
        Rows.Predicted.resize(Size);
        Rows.Corrected.resize(Size);
        Rows.Flows.resize(Size);
        Rows.FluxesX.resize(Size);
        Rows.FluxesZ.resize(Size);
        Strips.push_back(std::move(Rows));
    }
}

void WaterFlowSimulation::MeasureFluxes(std::span<const State> From, usize BeginRow, usize EndRow, Strip& Rows) const {
    const usize FirstFlowRow = BeginRow > ReachPerStage ? BeginRow - ReachPerStage : 0u;
    const usize LastFlowRow = std::min(EndRow + ReachPerStage, static_cast<usize>(CellCountZ) + 2u);
    for (usize Row = FirstFlowRow; Row < LastFlowRow; ++Row) {
        const usize RowStart = Row * Stride - Rows.FirstIndex;
        for (usize Index = RowStart + Reached[Row].Begin; Index < RowStart + Reached[Row].End; ++Index) {
            const State& Cell = From[Index];
            const f32 PerDepth = Cell.Depth > DryDepthM ? 1.0f / Cell.Depth : 0.0f;
            Rows.Flows[Index] = Flow{
                .Depth = Cell.Depth,
                .VelocityX = Cell.DischargeX * PerDepth,
                .VelocityZ = Cell.DischargeZ * PerDepth,
            };
        }
    }

    // Nothing flows through the faces around the reached cells, so only the faces before each of them are measured.
    std::vector<CellSides> Before(Stride);
    std::vector<CellSides> After(Stride);
    const auto MeasureRow = [&](usize Row, const Columns& Span, std::vector<CellSides>& Out) {
        const bool InsideGrid = Row > 0u && Row <= CellCountZ;
        for (usize X = Span.Begin; X < Span.End; ++X) {
            Out[X] = InsideGrid ? Kernel::Sides<false>(*this, Rows, Row * Stride + X) : CellSides{};
        }
    };
    MeasureRow(BeginRow - 1u, Reached[BeginRow], Before);
    for (usize Row = BeginRow; Row <= EndRow; ++Row) {
        const Columns& Span = Reached[Row];
        MeasureRow(Row, Row < EndRow ? Join(Span, Reached[Row + 1u]) : Span, After);
        for (usize X = Span.Begin; X < Span.End; ++X) {
            Rows.FluxesZ[Row * Stride + X - Rows.FirstIndex] = Kernel::Flux(Before[X], After[X]);
        }
        std::swap(Before, After);
    }
    for (usize Row = BeginRow; Row < EndRow; ++Row) {
        const Columns& Span = Reached[Row];
        CellSides Left{};
        for (usize X = Span.Begin; X < Span.End; ++X) {
            const CellSides Right = Kernel::Sides<true>(*this, Rows, Row * Stride + X);
            Rows.FluxesX[Row * Stride + X - Rows.FirstIndex] = Kernel::Flux(Left, Right);
            Left = Right;
        }
        Rows.FluxesX[Row * Stride + Span.End - Rows.FirstIndex] = Kernel::Flux(Left, CellSides{});
    }
}

void WaterFlowSimulation::AddStage(
    std::span<const State> From,
    f32 StepSec,
    usize BeginRow,
    usize EndRow,
    Strip& Rows,
    std::span<State> To
) const {
    MeasureFluxes(From, BeginRow, EndRow, Rows);
    const f32 StepPerCell = StepSec / CellSizeM;
    for (usize Row = BeginRow; Row < EndRow; ++Row) {
        for (usize Index = Row * Stride + Reached[Row].Begin; Index < Row * Stride + Reached[Row].End; ++Index) {
            if (HasGround[Index] == 0u) {
                continue;
            }
            const usize Local = Index - Rows.FirstIndex;
            const State& Old = From[Local];
            const FaceFlux& LowX = Rows.FluxesX[Local];
            const FaceFlux& HighX = Rows.FluxesX[Local + 1u];
            const FaceFlux& LowZ = Rows.FluxesZ[Local];
            const FaceFlux& HighZ = Rows.FluxesZ[Local + Stride];
            const f32 PushX = LowX.MomentumAfter - HighX.MomentumBefore + LowZ.MomentumAlong - HighZ.MomentumAlong;
            const f32 PushZ = LowZ.MomentumAfter - HighZ.MomentumBefore + LowX.MomentumAlong - HighX.MomentumAlong;
            const f32 Inflow = LowX.Mass - HighX.Mass + LowZ.Mass - HighZ.Mass;
            State New{
                .Depth = std::max(Old.Depth + StepPerCell * Inflow + StepSec * SourceDepthPerSec[Index], 0.0f),
            };
            if (New.Depth > DryDepthM) {
                f32 Friction = 0.0f;
                if (Old.Depth > DryDepthM) {
                    const Flow& Moving = Rows.Flows[Local];
                    const f32 Speed =
                        std::sqrt(Moving.VelocityX * Moving.VelocityX + Moving.VelocityZ * Moving.VelocityZ);
                    Friction =
                        GravityMps2 * ManningRoughness * ManningRoughness * Speed / (Old.Depth * std::cbrt(Old.Depth));
                }
                const f32 Kept = 1.0f / (1.0f + StepSec * Friction);
                New.DischargeX = Kept * (Old.DischargeX + StepPerCell * PushX);
                New.DischargeZ = Kept * (Old.DischargeZ + StepPerCell * PushZ);
            }
            To[Local] = New;
        }
    }
}

f32 WaterFlowSimulation::AdvanceStrip(f32 StepSec, f64 AverageWeight, Strip& Rows) {
    // The rows around the strip that the second stage reads are computed here too, so that strips never wait for each
    // other within a step.
    const usize PredictedBegin = Rows.BeginRow > ReachPerStage ? Rows.BeginRow - ReachPerStage : 1u;
    const usize PredictedEnd = std::min(Rows.EndRow + ReachPerStage, static_cast<usize>(CellCountZ) + 1u);
    const std::span<const State> From = std::span<const State>(Current).subspan(Rows.FirstIndex, Rows.Flows.size());
    AddStage(From, StepSec, PredictedBegin, PredictedEnd, Rows, Rows.Predicted);
    AddStage(Rows.Predicted, StepSec, Rows.BeginRow, Rows.EndRow, Rows, Rows.Corrected);

    f32 Fastest = 0.0f;
    for (usize Row = Rows.BeginRow; Row < Rows.EndRow; ++Row) {
        for (usize Index = Row * Stride + Reached[Row].Begin; Index < Row * Stride + Reached[Row].End; ++Index) {
            const State& Old = Current[Index];
            const State& End = Rows.Corrected[Index - Rows.FirstIndex];
            State New{.Depth = 0.5f * (Old.Depth + End.Depth)};
            if (New.Depth > DryDepthM) {
                New.DischargeX = 0.5f * (Old.DischargeX + End.DischargeX);
                New.DischargeZ = 0.5f * (Old.DischargeZ + End.DischargeZ);
                Sum& Total = Sums[Index];
                Total.Depth += AverageWeight * static_cast<f64>(New.Depth);
                Total.DischargeX += AverageWeight * static_cast<f64>(New.DischargeX);
                Total.DischargeZ += AverageWeight * static_cast<f64>(New.DischargeZ);
                const f32 Discharge = std::max(std::abs(New.DischargeX), std::abs(New.DischargeZ));
                Fastest = std::max(Fastest, Discharge / New.Depth + std::sqrt(GravityMps2 * New.Depth));
            }
            Next[Index] = New;
        }
    }
    return Fastest;
}

f32 WaterFlowSimulation::StepOnce(f32 StepSec, f64 AverageWeight) {
    Jobs->Wait(Jobs->ParallelFor(static_cast<u32>(Strips.size()), 1u, [&](u32 Index) {
        Strips[Index].FastestWave = AdvanceStrip(StepSec, AverageWeight, Strips[Index]);
    }));
    std::swap(Current, Next);
    for (usize Row = 1; Row <= CellCountZ; ++Row) {
        const Columns Span = Reached[Row];
        usize First = Span.Begin;
        while (First < Span.End && Current[Row * Stride + First].Depth == 0.0f) {
            ++First;
        }
        usize Last = Span.End;
        while (Last > First && Current[Row * Stride + Last - 1u].Depth == 0.0f) {
            --Last;
        }
        if (First < Last) {
            WidenReach(Row * Stride + First);
            WidenReach(Row * Stride + Last - 1u);
        }
    }
    return std::ranges::max(Strips, {}, &Strip::FastestWave).FastestWave;
}

std::vector<WaterAverageCell> WaterFlowSimulation::Advance(f64 DurationSec) {
    std::ranges::fill(Sums, Sum{});
    for (f64 ElapsedSec = 0.0; ElapsedSec < DurationSec;) {
        const f64 StepSec = std::min(static_cast<f64>(NextStepSec), DurationSec - ElapsedSec);
        const f32 Fastest = StepOnce(static_cast<f32>(StepSec), StepSec / DurationSec);
        NextStepSec = Fastest > 0.0f ? std::min(MaxStepSec, CourantNumber * CellSizeM / Fastest) : MaxStepSec;
        ElapsedSec += StepSec;
    }
    std::vector<WaterAverageCell> Average;
    Average.reserve(static_cast<usize>(CellCountX) * CellCountZ);
    for (usize Z = 0; Z < CellCountZ; ++Z) {
        for (usize X = 0; X < CellCountX; ++X) {
            const Sum& Cell = Sums[(Z + 1u) * Stride + X + 1u];
            Average.push_back(
                WaterAverageCell{
                    .DepthM = static_cast<f32>(Cell.Depth),
                    .DischargeXzSquareMPerSec =
                        core::Vec2{static_cast<f32>(Cell.DischargeX), static_cast<f32>(Cell.DischargeZ)},
                }
            );
        }
    }
    return Average;
}

core::Result<SettledWaterFlow> SettleWaterFlow(
    WaterFlowSimulation& Simulation,
    f64 InflowCubicMPerSec,
    f64 MaxDurationSec
) {
    f64 WindowSec = FirstAverageSec;
    SettledWaterFlow Flow{};
    Flow.Cells = Simulation.Advance(WindowSec);
    Flow.SimulatedSec = WindowSec;
    while (Flow.SimulatedSec < MaxDurationSec) {
        WindowSec *= 2.0;
        const f64 VolumeBefore = Simulation.MeasureVolumeCubicM();
        std::vector<WaterAverageCell> Next = Simulation.Advance(WindowSec);
        Flow.SimulatedSec += WindowSec;
        Flow.InflowImbalance =
            std::abs(Simulation.MeasureVolumeCubicM() - VolumeBefore) / (InflowCubicMPerSec * WindowSec);
        f64 Change = 0.0;
        f64 Total = 0.0;
        for (usize Index = 0; Index < Next.size(); ++Index) {
            const core::Vec2& New = Next[Index].DischargeXzSquareMPerSec;
            Change += static_cast<f64>(glm::distance(New, Flow.Cells[Index].DischargeXzSquareMPerSec));
            Total += static_cast<f64>(glm::length(New));
        }
        Flow.FlowChange = Total > 0.0 ? Change / Total : 0.0;
        Flow.Cells = std::move(Next);
        if (!std::isfinite(Change) || !std::isfinite(Flow.InflowImbalance)) {
            return core::Fail(core::ErrorCode::Internal, "the water simulation broke down (values are not finite)");
        }
        if (Flow.FlowChange <= SettledFlowChange && Flow.InflowImbalance <= SettledInflowImbalance) {
            return Flow;
        }
    }
    return core::Fail(
        core::ErrorCode::InvalidData,
        std::format(
            "the water did not settle in {:.0f} simulated seconds: the flow still changes by {:.1f} % and {:.1f} % of "
            "the inflow has not left; check that it has a way out, or raise max_duration_sec",
            Flow.SimulatedSec,
            Flow.FlowChange * 100.0,
            Flow.InflowImbalance * 100.0
        )
    );
}

}  // namespace plana::cooker
