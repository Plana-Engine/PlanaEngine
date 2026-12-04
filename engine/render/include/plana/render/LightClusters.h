#pragma once

// Clustered forward light binning. The view frustum is split into screen tiles x exponential depth slices; each
// cluster gets the list of local lights whose bounding sphere touches it. Binning runs on the CPU once per frame
// (deterministic, and the per-cluster statistics come for free); the PBR / Toon fragment shaders look up their
// cluster from the pixel position and view depth and only loop over that list.

#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

struct LightClusterGrid {
    u32 TilesX = 16;
    u32 TilesY = 9;
    u32 Slices = 24;
    // Lights beyond this many in one cluster are dropped (LightClusterStats::DroppedIndices).
    u32 MaxLightsPerCluster = 64;

    [[nodiscard]] u32 GetClusterCount() const noexcept {
        return TilesX * TilesY * Slices;
    }
};

// Perspective camera the clusters are built for (CameraData values).
struct LightClusterView {
    f32 TangentHalfFovY = 0.5f;
    f32 AspectRatio = 16.0f / 9.0f;
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
};

// Bounding sphere of one light in right-handed view space (camera looks down -Z).
struct LightClusterSphere {
    core::Vec3 ViewCenter{0.0f, 0.0f, 0.0f};
    f32 Radius = 0.0f;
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
    // Two entries per cluster: offset into LightIndices, light count. Cluster index =
    // (Slice * TilesY + TileY) * TilesX + TileX, tile row 0 at the top of the screen.
    std::vector<u32> ClusterOffsetCount;
    // Light indices (input order) per cluster, ascending within a cluster.
    std::vector<u32> LightIndices;
    // Depth slice of a positive view depth d: floor(log(d) * ZScale + ZBias), clamped to the grid.
    f32 ZScale = 0.0f;
    f32 ZBias = 0.0f;
    LightClusterStats Stats{};

    // Working storage BuildLightClusters keeps between calls so a frame with the same grid and a similar light
    // count allocates nothing. Contents are meaningless outside the call.
    struct ScratchBuffers {
        // View depth of each slice boundary (Slices + 1 entries).
        std::vector<f32> SliceDepths;
        // Per slice: view-space X interval of each tile column, Y interval of each tile row (Min, Max pairs).
        std::vector<f32> ColumnX;
        std::vector<f32> RowY;
        std::vector<u32> PairCluster;
        std::vector<u32> PairLight;
        std::vector<u32> Counts;
    } Scratch;
};

// Bounding sphere of a spot cone (apex Position, unit Direction, length Range, half-angle OuterAngleRadians).
[[nodiscard]] LightClusterSphere ComputeSpotBoundingSphere(
    const core::Vec3& Position,
    const core::Vec3& Direction,
    f32 Range,
    f32 OuterAngleRadians
) noexcept;

// Bins the lights into Grid's clusters for View. Reuses Out's storage (results and Out.Scratch). Each light only
// tests the tiles its sphere's X and Y extents reach in each slice it spans.
void BuildLightClusters(
    const LightClusterGrid& Grid,
    const LightClusterView& View,
    std::span<const LightClusterSphere> Lights,
    LightClusterResult& Out
);

// Cluster index of a pixel (normalized screen position, 0..1 with y down) at a positive view depth, as the
// shaders compute it.
[[nodiscard]] u32 ComputeLightClusterIndex(
    const LightClusterGrid& Grid,
    const LightClusterResult& Result,
    f32 ScreenU,
    f32 ScreenV,
    f32 ViewDepth
) noexcept;

}  // namespace plana::render
