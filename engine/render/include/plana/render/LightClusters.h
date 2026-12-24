#pragma once

#include <array>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/ViewShape.h"

namespace plana::render {

struct LightClusterGrid {
    u32 TilesX = 16;
    u32 TilesY = 9;
    u32 Slices = 24;
    u32 MaxLightsPerCluster = 64;

    [[nodiscard]] u32 GetClusterCount() const noexcept {
        return TilesX * TilesY * Slices;
    }
};

struct LightClusterView {
    ViewShape Shape{.HalfSlope = core::Vec2{0.5f * 16.0f / 9.0f, 0.5f}};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
};

struct LightClusterSphere {
    core::Vec3 ViewCenter{0.0f, 0.0f, 0.0f};
    f32 Radius = 0.0f;
};

// A box turned any way. A decal is flat, so a sphere around it would reach clusters that the decal is far from.
struct LightClusterBox {
    core::Vec3 ViewCenter{0.0f, 0.0f, 0.0f};
    // Each from the center to the middle of a side, at right angles to the others.
    std::array<core::Vec3, 3> ViewHalfAxes{};
};

struct LightClusterStats {
    u32 LightCount = 0;
    u32 NonEmptyClusters = 0;
    u32 MaxLightsPerCluster = 0;
    f32 AverageLightsPerNonEmptyCluster = 0.0f;
    u32 TotalIndices = 0;
    u32 DroppedIndices = 0;
};

struct LightClusterResult {
    std::vector<u32> ClusterOffsetCount;
    std::vector<u32> LightIndices;
    f32 ZScale = 0.0f;
    f32 ZBias = 0.0f;
    LightClusterStats Stats{};

    struct ScratchBuffers {
        std::vector<f32> SliceDepths;
        std::vector<f32> ColumnX;
        std::vector<f32> RowY;
        std::vector<u32> PairCluster;
        std::vector<u32> PairLight;
        std::vector<u32> Counts;
    } Scratch;
};

[[nodiscard]] LightClusterSphere ComputeSpotBoundingSphere(
    const core::Vec3& Position,
    const core::Vec3& Direction,
    f32 Range,
    f32 OuterAngleRadians
) noexcept;

void BuildLightClusters(
    const LightClusterGrid& Grid,
    const LightClusterView& View,
    std::span<const LightClusterSphere> Lights,
    LightClusterResult& Out
);

void BuildBoxClusters(
    const LightClusterGrid& Grid,
    const LightClusterView& View,
    std::span<const LightClusterBox> Boxes,
    LightClusterResult& Out
);

[[nodiscard]] u32 ComputeLightClusterIndex(
    const LightClusterGrid& Grid,
    const LightClusterResult& Result,
    f32 ScreenU,
    f32 ScreenV,
    f32 ViewDepth
) noexcept;

}  // namespace plana::render
