#include "GroundCoverPlacement.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <span>

#include "plana/asset/Terrain.h"
#include "plana/core/Random.h"

namespace plana::render_extract {

namespace {

// Few enough for a draw to be left out as a whole, enough for the draws to stay few.
constexpr f32 WantedCopiesPerPatch = 512.0f;
constexpr f32 MinPatchEdgeM = 4.0f;
constexpr f32 MaxPatchEdgeM = 64.0f;

struct PatchGrid {
    core::UVec2 Patches{1u, 1u};
    core::Vec2 PatchSizeM{1.0f, 1.0f};
    core::Vec2 CornerM{0.0f, 0.0f};
    f32 CopiesPerPatch = 0.0f;
};

PatchGrid MakePatchGrid(const landscape::GroundCoverComponent& Cover) {
    const core::Vec2 Size = glm::max(Cover.SizeM, core::Vec2{0.0f});
    const f32 Spacing = std::max(Cover.SpacingM, 1.0e-3f);
    const f32 PerM2 = std::min(
        1.0f / (Spacing * Spacing),
        static_cast<f32>(MaxGroundCoverCopies) / std::max(Size.x * Size.y, 1.0e-3f)
    );
    const f32 Edge = std::clamp(std::sqrt(WantedCopiesPerPatch / PerM2), MinPatchEdgeM, MaxPatchEdgeM);
    PatchGrid Grid;
    Grid.Patches = glm::max(core::UVec2{glm::ceil(Size / Edge)}, core::UVec2{1u});
    Grid.PatchSizeM = Size / core::Vec2{Grid.Patches};
    Grid.CornerM = Size * -0.5f;
    Grid.CopiesPerPatch = PerM2 * Grid.PatchSizeM.x * Grid.PatchSizeM.y;
    return Grid;
}

// Points that fill a square evenly from the first one on: M. Roberts, "The Unreasonable Effectiveness of Quasirandom
// Sequences" (2018).
core::Vec2 EvenlySpreadPoint(u32 Index, core::Vec2 Start) {
    constexpr f64 StepX = 0.7548776662466927;
    constexpr f64 StepY = 0.5698402909980532;
    const f64 X = static_cast<f64>(Start.x) + StepX * Index;
    const f64 Y = static_cast<f64>(Start.y) + StepY * Index;
    return {static_cast<f32>(X - std::floor(X)), static_cast<f32>(Y - std::floor(Y))};
}

core::Quat RandomStance(core::RandomStream& Random, core::Degrees MaxTilt) {
    const f32 TiltTowardRadians = Random.NextFloatInRange(0.0f, glm::two_pi<f32>());
    const f32 TiltRadians = core::ToRadians(MaxTilt).Value * Random.NextFloat01();
    const f32 YawRadians = Random.NextFloatInRange(0.0f, glm::two_pi<f32>());
    const core::Vec3 TiltAxis{std::cos(TiltTowardRadians), 0.0f, std::sin(TiltTowardRadians)};
    return glm::angleAxis(TiltRadians, TiltAxis) * glm::angleAxis(YawRadians, core::Axis::Up);
}

// Moves a copy from the XZ plane onto the terrain. False where nothing grows; GrowsBelow is a random number from 0
// to 1.
[[nodiscard]] bool StandOnGround(
    const landscape::GroundCoverComponent& Cover,
    const GroundUnderCover& Ground,
    f32 GrowsBelow,
    GroundCoverCopy& InOutCopy
) {
    const core::Vec3 InTerrain{Ground.CoverToTerrain * core::Vec4{InOutCopy.Position, 1.0f}};
    const std::optional<asset::TerrainSample> Sample = asset::SampleTerrain(Ground.Terrain, {InTerrain.x, InTerrain.z});
    if (!Sample) {
        return true;
    }
    f32 Density = 0.0f;
    for (u32 Layer = 0; Layer < asset::TerrainLayerCount; ++Layer) {
        Density += Sample->LayerWeights.at(Layer) * Cover.LayerDensityScale[static_cast<i32>(Layer)];
    }
    const f32 FlattestAllowed = std::cos(core::ToRadians(Cover.MaxSlopeDeg).Value);
    if (GrowsBelow >= Density || Sample->Normal.y < FlattestAllowed) {
        return false;
    }
    const core::Mat4 TerrainToCover = glm::inverse(Ground.CoverToTerrain);
    InOutCopy.Position = core::Vec3{TerrainToCover * core::Vec4{InTerrain.x, Sample->HeightM, InTerrain.z, 1.0f}};
    const core::Vec3 Normal = glm::normalize(glm::transpose(core::Mat3{Ground.CoverToTerrain}) * Sample->Normal);
    const core::Vec3 Up = glm::normalize(glm::mix(core::Axis::Up, Normal, Cover.SlopeAlignWeight));
    InOutCopy.Rotation = core::ShortestArcRotation(core::Axis::Up, Up) * InOutCopy.Rotation;
    return true;
}

// A sphere around the copies, to leave the patch out as a whole.
void MeasurePatch(GroundCoverPatch& Patch, std::span<const GroundCoverCopy> Copies) {
    core::Vec3 Low{std::numeric_limits<f32>::max()};
    core::Vec3 High{std::numeric_limits<f32>::lowest()};
    for (const GroundCoverCopy& Copy : Copies) {
        Low = glm::min(Low, Copy.Position);
        High = glm::max(High, Copy.Position);
    }
    Patch.Center = 0.5f * (Low + High);
    Patch.RadiusM = 0.5f * glm::length(High - Low);
}

void FillPatch(
    const landscape::GroundCoverComponent& Cover,
    const GroundUnderCover* Ground,
    const PatchGrid& Grid,
    core::UVec2 Cell,
    GroundCoverPlacement& Out
) {
    core::RandomStream Random = core::RandomStream::FromKeys({Cover.Seed, Cell.x, Cell.y});
    const auto Count = static_cast<u32>(Grid.CopiesPerPatch + Random.NextFloat01());
    if (Count == 0u) {
        return;
    }
    const core::Vec2 Corner = Grid.CornerM + core::Vec2{Cell} * Grid.PatchSizeM;
    const f32 ViewDistance = std::max(Cover.ViewDistanceM, 0.0f);
    const f32 FullDensityDistance = std::clamp(Cover.FullDensityDistanceM, 0.0f, ViewDistance);
    // Breaks up the lattice that the evenly spread points form.
    const f32 Jitter = 0.7f / std::sqrt(static_cast<f32>(Count));
    const core::Vec2 Start{Random.NextFloat01(), Random.NextFloat01()};
    const auto First = static_cast<u32>(Out.Copies.size());
    for (u32 Index = 0; Index < Count; ++Index) {
        const core::Vec2 Shift{Random.NextFloatInRange(-0.5f, 0.5f), Random.NextFloatInRange(-0.5f, 0.5f)};
        const core::Vec2 InPatch =
            glm::clamp(EvenlySpreadPoint(Index, Start) + Shift * Jitter, core::Vec2{0.0f}, core::Vec2{1.0f});
        const core::Vec2 Place = Corner + InPatch * Grid.PatchSizeM;
        const f32 Rank = (static_cast<f32>(Index) + 0.5f) / static_cast<f32>(Count);
        GroundCoverCopy Copy{
            .Position = {Place.x, 0.0f, Place.y},
            .Scale = Random.NextFloatInRange(Cover.MinScale, Cover.MaxScale),
            .Rotation = RandomStance(Random, Cover.MaxTiltDeg),
            .VisibleDistanceM = glm::mix(ViewDistance, FullDensityDistance, Rank),
        };
        const f32 GrowsBelow = Random.NextFloat01();
        if (Ground == nullptr || StandOnGround(Cover, *Ground, GrowsBelow, Copy)) {
            Out.Copies.push_back(Copy);
        }
    }
    GroundCoverPatch Patch{.First = First, .Count = static_cast<u32>(Out.Copies.size()) - First};
    if (Patch.Count > 0u) {
        MeasurePatch(Patch, std::span(Out.Copies).subspan(First));
        Out.Patches.push_back(Patch);
    }
}

}  // namespace

GroundCoverPlacement PlaceGroundCover(const landscape::GroundCoverComponent& Cover, const GroundUnderCover* Ground) {
    const PatchGrid Grid = MakePatchGrid(Cover);
    GroundCoverPlacement Placement;
    for (u32 Z = 0; Z < Grid.Patches.y; ++Z) {
        for (u32 X = 0; X < Grid.Patches.x; ++X) {
            FillPatch(Cover, Ground, Grid, core::UVec2{X, Z}, Placement);
        }
    }
    return Placement;
}

}  // namespace plana::render_extract
