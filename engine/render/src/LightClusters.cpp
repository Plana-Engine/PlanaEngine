#include "plana/render/LightClusters.h"

#include <algorithm>
#include <cmath>

namespace plana::render {

namespace {

struct ClusterBounds {
    core::Vec3 Min{0.0f, 0.0f, 0.0f};
    core::Vec3 Max{0.0f, 0.0f, 0.0f};
};

[[nodiscard]] f32 SliceDepth(const LightClusterView& View, u32 Slice, u32 SliceCount) noexcept {
    const f32 T = static_cast<f32>(Slice) / static_cast<f32>(SliceCount);
    return View.NearPlane * std::pow(View.FarPlane / View.NearPlane, T);
}

[[nodiscard]] u32 DepthToSlice(const LightClusterResult& Result, u32 SliceCount, f32 Depth) noexcept {
    const f32 SliceF = (std::log(std::max(Depth, 1.0e-4f)) * Result.ZScale) + Result.ZBias;
    const f32 Clamped = std::clamp(SliceF, 0.0f, static_cast<f32>(SliceCount - 1u));
    return static_cast<u32>(Clamped);
}

// Range of Ndc * Depth over Ndc in [Ndc0, Ndc1] and Depth in [Near, Far] (both factors bounded, product extremes are
// at the corners).
void SpanRange(f32 Ndc0, f32 Ndc1, f32 Near, f32 Far, f32 Scale, f32& OutMin, f32& OutMax) noexcept {
    const f32 A = Ndc0 * Near;
    const f32 B = Ndc0 * Far;
    const f32 C = Ndc1 * Near;
    const f32 D = Ndc1 * Far;
    OutMin = std::min({A, B, C, D}) * Scale;
    OutMax = std::max({A, B, C, D}) * Scale;
}

[[nodiscard]] bool SphereTouchesBox(const LightClusterSphere& Sphere, const ClusterBounds& Box) noexcept {
    const core::Vec3 Closest = glm::clamp(Sphere.ViewCenter, Box.Min, Box.Max);
    const core::Vec3 Delta = Sphere.ViewCenter - Closest;
    return glm::dot(Delta, Delta) <= Sphere.Radius * Sphere.Radius;
}

}  // namespace

LightClusterSphere ComputeSpotBoundingSphere(
    const core::Vec3& Position,
    const core::Vec3& Direction,
    f32 Range,
    f32 OuterAngleRadians
) noexcept {
    const f32 Angle = std::clamp(OuterAngleRadians, 0.0f, glm::radians(89.9f));
    const f32 CosAngle = std::cos(Angle);
    // Narrow cones: the sphere through the apex and the cap rim. Wide cones: the cap's own circle.
    if (Angle <= glm::radians(45.0f)) {
        const f32 Radius = Range / (2.0f * CosAngle);
        return LightClusterSphere{.ViewCenter = Position + (Direction * Radius), .Radius = Radius};
    }
    return LightClusterSphere{
        .ViewCenter = Position + (Direction * (Range * CosAngle)),
        .Radius = Range * std::sin(Angle),
    };
}

void BuildLightClusters(
    const LightClusterGrid& Grid,
    const LightClusterView& View,
    std::span<const LightClusterSphere> Lights,
    LightClusterResult& Out
) {
    const u32 ClusterCount = Grid.GetClusterCount();
    const f32 Near = std::max(View.NearPlane, 1.0e-3f);
    const f32 Far = std::max(View.FarPlane, Near * 1.01f);
    const LightClusterView SafeView{
        .HalfFovSlopeY = View.HalfFovSlopeY,
        .AspectRatio = (View.AspectRatio > 1.0e-4f) ? View.AspectRatio : 1.0f,
        .NearPlane = Near,
        .FarPlane = Far,
    };
    const f32 LogRange = std::log(Far / Near);
    Out.ZScale = static_cast<f32>(Grid.Slices) / LogRange;
    Out.ZBias = -static_cast<f32>(Grid.Slices) * std::log(Near) / LogRange;
    Out.ClusterOffsetCount.assign(static_cast<usize>(ClusterCount) * 2u, 0u);
    Out.LightIndices.clear();
    Out.Stats = LightClusterStats{.LightCount = static_cast<u32>(Lights.size())};
    if (Lights.empty() || ClusterCount == 0u) {
        return;
    }

    // View-space bounds of every cluster are separable: X depends on (slice, column), Y on (slice, row), Z on the
    // slice. Keep the per-slice column and row intervals; a cluster box is their product.
    LightClusterResult::ScratchBuffers& Scratch = Out.Scratch;
    Scratch.ColumnX.resize(static_cast<usize>(Grid.Slices) * Grid.TilesX * 2u);
    Scratch.RowY.resize(static_cast<usize>(Grid.Slices) * Grid.TilesY * 2u);
    Scratch.SliceDepths.resize(static_cast<usize>(Grid.Slices) + 1u);
    for (u32 Slice = 0; Slice <= Grid.Slices; ++Slice) {
        Scratch.SliceDepths[Slice] = SliceDepth(SafeView, Slice, Grid.Slices);
    }
    const f32 HalfFovSlopeX = SafeView.HalfFovSlopeY * SafeView.AspectRatio;
    const f32 HalfFovSlopeY = SafeView.HalfFovSlopeY;
    for (u32 Slice = 0; Slice < Grid.Slices; ++Slice) {
        const f32 SliceNear = Scratch.SliceDepths[Slice];
        const f32 SliceFar = Scratch.SliceDepths[Slice + 1u];
        for (u32 TileY = 0; TileY < Grid.TilesY; ++TileY) {
            // Tile row 0 is the top of the screen (view +Y).
            const f32 NdcTop = 1.0f - (2.0f * static_cast<f32>(TileY) / static_cast<f32>(Grid.TilesY));
            const f32 NdcBottom = 1.0f - (2.0f * static_cast<f32>(TileY + 1u) / static_cast<f32>(Grid.TilesY));
            const usize Slot = ((static_cast<usize>(Slice) * Grid.TilesY) + TileY) * 2u;
            SpanRange(
                NdcBottom,
                NdcTop,
                SliceNear,
                SliceFar,
                HalfFovSlopeY,
                Scratch.RowY[Slot],
                Scratch.RowY[Slot + 1u]
            );
        }
        for (u32 TileX = 0; TileX < Grid.TilesX; ++TileX) {
            const f32 NdcLeft = -1.0f + (2.0f * static_cast<f32>(TileX) / static_cast<f32>(Grid.TilesX));
            const f32 NdcRight = -1.0f + (2.0f * static_cast<f32>(TileX + 1u) / static_cast<f32>(Grid.TilesX));
            const usize Slot = ((static_cast<usize>(Slice) * Grid.TilesX) + TileX) * 2u;
            SpanRange(
                NdcLeft,
                NdcRight,
                SliceNear,
                SliceFar,
                HalfFovSlopeX,
                Scratch.ColumnX[Slot],
                Scratch.ColumnX[Slot + 1u]
            );
        }
    }

    // Pass 1: (cluster, light) pairs in light order; pass 2: counting sort by cluster keeps lights ascending.
    Scratch.PairCluster.clear();
    Scratch.PairLight.clear();
    Scratch.Counts.assign(ClusterCount, 0u);
    for (u32 LightIndex = 0; LightIndex < static_cast<u32>(Lights.size()); ++LightIndex) {
        const LightClusterSphere& Sphere = Lights[LightIndex];
        if (!(Sphere.Radius > 0.0f)) {
            continue;
        }
        const f32 Depth = -Sphere.ViewCenter.z;
        if (Depth + Sphere.Radius < Near || Depth - Sphere.Radius > Far) {
            continue;
        }
        // Per-axis prefilter: a sphere that touches a box overlaps it on every axis. The slack keeps the prefilter
        // conservative against rounding; SphereTouchesBox below decides exactly as a full scan would.
        const f32 Reach = (Sphere.Radius * 1.0001f) + 1.0e-5f;
        const f32 LowX = Sphere.ViewCenter.x - Reach;
        const f32 HighX = Sphere.ViewCenter.x + Reach;
        const f32 LowY = Sphere.ViewCenter.y - Reach;
        const f32 HighY = Sphere.ViewCenter.y + Reach;
        const u32 FirstSlice = DepthToSlice(Out, Grid.Slices, Depth - Sphere.Radius);
        const u32 LastSlice = DepthToSlice(Out, Grid.Slices, Depth + Sphere.Radius);
        for (u32 Slice = FirstSlice; Slice <= LastSlice; ++Slice) {
            const f32 SliceNear = Scratch.SliceDepths[Slice];
            const f32 SliceFar = Scratch.SliceDepths[Slice + 1u];
            const usize RowBase = static_cast<usize>(Slice) * Grid.TilesY * 2u;
            const usize ColumnBase = static_cast<usize>(Slice) * Grid.TilesX * 2u;
            for (u32 TileY = 0; TileY < Grid.TilesY; ++TileY) {
                const f32 MinY = Scratch.RowY[RowBase + (static_cast<usize>(TileY) * 2u)];
                const f32 MaxY = Scratch.RowY[RowBase + (static_cast<usize>(TileY) * 2u) + 1u];
                if (HighY < MinY || LowY > MaxY) {
                    continue;
                }
                for (u32 TileX = 0; TileX < Grid.TilesX; ++TileX) {
                    const f32 MinX = Scratch.ColumnX[ColumnBase + (static_cast<usize>(TileX) * 2u)];
                    const f32 MaxX = Scratch.ColumnX[ColumnBase + (static_cast<usize>(TileX) * 2u) + 1u];
                    if (HighX < MinX || LowX > MaxX) {
                        continue;
                    }
                    const ClusterBounds Box{
                        .Min = core::Vec3{MinX, MinY, -SliceFar},
                        .Max = core::Vec3{MaxX, MaxY, -SliceNear},
                    };
                    if (!SphereTouchesBox(Sphere, Box)) {
                        continue;
                    }
                    const u32 Cluster = (((Slice * Grid.TilesY) + TileY) * Grid.TilesX) + TileX;
                    if (Scratch.Counts[Cluster] >= Grid.MaxLightsPerCluster) {
                        ++Out.Stats.DroppedIndices;
                        continue;
                    }
                    ++Scratch.Counts[Cluster];
                    Scratch.PairCluster.push_back(Cluster);
                    Scratch.PairLight.push_back(LightIndex);
                }
            }
        }
    }

    u32 Running = 0;
    for (u32 Cluster = 0; Cluster < ClusterCount; ++Cluster) {
        Out.ClusterOffsetCount[static_cast<usize>(Cluster) * 2u] = Running;
        Running += Scratch.Counts[Cluster];
        if (Scratch.Counts[Cluster] > 0u) {
            ++Out.Stats.NonEmptyClusters;
            Out.Stats.MaxLightsPerCluster = std::max(Out.Stats.MaxLightsPerCluster, Scratch.Counts[Cluster]);
        }
    }
    Out.LightIndices.assign(Running, 0u);
    for (usize Pair = 0; Pair < Scratch.PairCluster.size(); ++Pair) {
        const usize Slot = static_cast<usize>(Scratch.PairCluster[Pair]) * 2u;
        Out.LightIndices[Out.ClusterOffsetCount[Slot] + Out.ClusterOffsetCount[Slot + 1u]] = Scratch.PairLight[Pair];
        ++Out.ClusterOffsetCount[Slot + 1u];
    }
    Out.Stats.TotalIndices = Running;
    if (Out.Stats.NonEmptyClusters > 0u) {
        Out.Stats.AverageLightsPerNonEmptyCluster =
            static_cast<f32>(Running) / static_cast<f32>(Out.Stats.NonEmptyClusters);
    }
}

u32 ComputeLightClusterIndex(
    const LightClusterGrid& Grid,
    const LightClusterResult& Result,
    f32 ScreenU,
    f32 ScreenV,
    f32 ViewDepth
) noexcept {
    const u32 TileX =
        std::min(static_cast<u32>(std::max(ScreenU, 0.0f) * static_cast<f32>(Grid.TilesX)), Grid.TilesX - 1u);
    const u32 TileY =
        std::min(static_cast<u32>(std::max(ScreenV, 0.0f) * static_cast<f32>(Grid.TilesY)), Grid.TilesY - 1u);
    const u32 Slice = DepthToSlice(Result, Grid.Slices, ViewDepth);
    return (((Slice * Grid.TilesY) + TileY) * Grid.TilesX) + TileX;
}

}  // namespace plana::render
