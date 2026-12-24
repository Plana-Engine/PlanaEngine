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

void SpanRange(f32 Ndc0, f32 Ndc1, f32 HalfAtNear, f32 HalfAtFar, f32& OutMin, f32& OutMax) noexcept {
    const f32 A = Ndc0 * HalfAtNear;
    const f32 B = Ndc0 * HalfAtFar;
    const f32 C = Ndc1 * HalfAtNear;
    const f32 D = Ndc1 * HalfAtFar;
    OutMin = std::min({A, B, C, D});
    OutMax = std::max({A, B, C, D});
}

// How far the shape reaches from its center along each axis of the view.
[[nodiscard]] core::Vec3 ReachOf(const LightClusterSphere& Sphere) noexcept {
    return core::Vec3{Sphere.Radius};
}

[[nodiscard]] core::Vec3 ReachOf(const LightClusterBox& Box) noexcept {
    return glm::abs(Box.ViewHalfAxes[0]) + glm::abs(Box.ViewHalfAxes[1]) + glm::abs(Box.ViewHalfAxes[2]);
}

[[nodiscard]] bool TouchesCluster(const LightClusterSphere& Sphere, const ClusterBounds& Box) noexcept {
    const core::Vec3 Closest = glm::clamp(Sphere.ViewCenter, Box.Min, Box.Max);
    const core::Vec3 Delta = Sphere.ViewCenter - Closest;
    return glm::dot(Delta, Delta) <= Sphere.Radius * Sphere.Radius;
}

// Looks for a gap along the axes of the box; the caller has looked along those of the view. What only a gap across two
// edges tells apart counts as touching.
[[nodiscard]] bool TouchesCluster(const LightClusterBox& Box, const ClusterBounds& Cluster) noexcept {
    const core::Vec3 FromCenter = ((Cluster.Min + Cluster.Max) * 0.5f) - Box.ViewCenter;
    const core::Vec3 ClusterReach = (Cluster.Max - Cluster.Min) * 0.5f;
    return std::ranges::all_of(Box.ViewHalfAxes, [&](const core::Vec3& HalfAxis) {
        const f32 Reach = glm::dot(HalfAxis, HalfAxis) + glm::dot(glm::abs(HalfAxis), ClusterReach);
        return std::abs(glm::dot(FromCenter, HalfAxis)) <= Reach * 1.0001f;
    });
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
    if (Angle <= glm::radians(45.0f)) {
        const f32 Radius = Range / (2.0f * CosAngle);
        return LightClusterSphere{.ViewCenter = Position + (Direction * Radius), .Radius = Radius};
    }
    return LightClusterSphere{
        .ViewCenter = Position + (Direction * (Range * CosAngle)),
        .Radius = Range * std::sin(Angle),
    };
}

namespace {

// The X range of every tile column and the Y range of every tile row, in each depth slice.
void ComputeTileRanges(const LightClusterGrid& Grid, const LightClusterView& View, LightClusterResult& Out) {
    LightClusterResult::ScratchBuffers& Scratch = Out.Scratch;
    Scratch.ColumnX.resize(static_cast<usize>(Grid.Slices) * Grid.TilesX * 2u);
    Scratch.RowY.resize(static_cast<usize>(Grid.Slices) * Grid.TilesY * 2u);
    Scratch.SliceDepths.resize(static_cast<usize>(Grid.Slices) + 1u);
    for (u32 Slice = 0; Slice <= Grid.Slices; ++Slice) {
        Scratch.SliceDepths[Slice] = SliceDepth(View, Slice, Grid.Slices);
    }
    for (u32 Slice = 0; Slice < Grid.Slices; ++Slice) {
        const core::Vec2 HalfAtNear = View.Shape.HalfExtentAt(Scratch.SliceDepths[Slice]);
        const core::Vec2 HalfAtFar = View.Shape.HalfExtentAt(Scratch.SliceDepths[Slice + 1u]);
        for (u32 TileY = 0; TileY < Grid.TilesY; ++TileY) {
            const f32 NdcTop = 1.0f - (2.0f * static_cast<f32>(TileY) / static_cast<f32>(Grid.TilesY));
            const f32 NdcBottom = 1.0f - (2.0f * static_cast<f32>(TileY + 1u) / static_cast<f32>(Grid.TilesY));
            const usize Slot = ((static_cast<usize>(Slice) * Grid.TilesY) + TileY) * 2u;
            SpanRange(NdcBottom, NdcTop, HalfAtNear.y, HalfAtFar.y, Scratch.RowY[Slot], Scratch.RowY[Slot + 1u]);
        }
        for (u32 TileX = 0; TileX < Grid.TilesX; ++TileX) {
            const f32 NdcLeft = -1.0f + (2.0f * static_cast<f32>(TileX) / static_cast<f32>(Grid.TilesX));
            const f32 NdcRight = -1.0f + (2.0f * static_cast<f32>(TileX + 1u) / static_cast<f32>(Grid.TilesX));
            const usize Slot = ((static_cast<usize>(Slice) * Grid.TilesX) + TileX) * 2u;
            SpanRange(NdcLeft, NdcRight, HalfAtNear.x, HalfAtFar.x, Scratch.ColumnX[Slot], Scratch.ColumnX[Slot + 1u]);
        }
    }
}

void AddLightToCluster(const LightClusterGrid& Grid, u32 Cluster, u32 LightIndex, LightClusterResult& Out) {
    LightClusterResult::ScratchBuffers& Scratch = Out.Scratch;
    if (Scratch.Counts[Cluster] >= Grid.MaxLightsPerCluster) {
        ++Out.Stats.DroppedIndices;
        return;
    }
    ++Scratch.Counts[Cluster];
    Scratch.PairCluster.push_back(Cluster);
    Scratch.PairLight.push_back(LightIndex);
}

template <typename TShape>
void AddLightToSlice(
    const LightClusterGrid& Grid,
    const TShape& Shape,
    u32 LightIndex,
    u32 Slice,
    LightClusterResult& Out
) {
    const LightClusterResult::ScratchBuffers& Scratch = Out.Scratch;
    // A little wider than the shape, so rounding never drops a cluster that TouchesCluster would accept.
    const core::Vec3 ShapeReach = (ReachOf(Shape) * 1.0001f) + 1.0e-5f;
    const auto Overlaps = [](f32 Center, f32 Reach, f32 Low, f32 High) {
        return Center + Reach >= Low && Center - Reach <= High;
    };
    for (u32 TileY = 0; TileY < Grid.TilesY; ++TileY) {
        const usize Row = ((static_cast<usize>(Slice) * Grid.TilesY) + TileY) * 2u;
        const f32 MinY = Scratch.RowY[Row];
        const f32 MaxY = Scratch.RowY[Row + 1u];
        if (!Overlaps(Shape.ViewCenter.y, ShapeReach.y, MinY, MaxY)) {
            continue;
        }
        for (u32 TileX = 0; TileX < Grid.TilesX; ++TileX) {
            const usize Column = ((static_cast<usize>(Slice) * Grid.TilesX) + TileX) * 2u;
            const ClusterBounds Box{
                .Min = core::Vec3{Scratch.ColumnX[Column], MinY, -Scratch.SliceDepths[Slice + 1u]},
                .Max = core::Vec3{Scratch.ColumnX[Column + 1u], MaxY, -Scratch.SliceDepths[Slice]},
            };
            if (Overlaps(Shape.ViewCenter.x, ShapeReach.x, Box.Min.x, Box.Max.x) && TouchesCluster(Shape, Box)) {
                const u32 Cluster = (((Slice * Grid.TilesY) + TileY) * Grid.TilesX) + TileX;
                AddLightToCluster(Grid, Cluster, LightIndex, Out);
            }
        }
    }
}

// Turns the (cluster, light) pairs into one index list with an offset and a count per cluster.
void PackClusterLists(u32 ClusterCount, LightClusterResult& Out) {
    const LightClusterResult::ScratchBuffers& Scratch = Out.Scratch;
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

template <typename TShape>
void BuildClusters(
    const LightClusterGrid& Grid,
    const LightClusterView& View,
    std::span<const TShape> Lights,
    LightClusterResult& Out
) {
    const u32 ClusterCount = Grid.GetClusterCount();
    const f32 Near = std::max(View.NearPlane, 1.0e-3f);
    const f32 Far = std::max(View.FarPlane, Near * 1.01f);
    const f32 LogRange = std::log(Far / Near);
    Out.ZScale = static_cast<f32>(Grid.Slices) / LogRange;
    Out.ZBias = -static_cast<f32>(Grid.Slices) * std::log(Near) / LogRange;
    Out.ClusterOffsetCount.assign(static_cast<usize>(ClusterCount) * 2u, 0u);
    Out.LightIndices.clear();
    Out.Stats = LightClusterStats{.LightCount = static_cast<u32>(Lights.size())};
    if (Lights.empty() || ClusterCount == 0u) {
        return;
    }
    ComputeTileRanges(Grid, LightClusterView{.Shape = View.Shape, .NearPlane = Near, .FarPlane = Far}, Out);
    Out.Scratch.PairCluster.clear();
    Out.Scratch.PairLight.clear();
    Out.Scratch.Counts.assign(ClusterCount, 0u);
    for (u32 LightIndex = 0; LightIndex < static_cast<u32>(Lights.size()); ++LightIndex) {
        const TShape& Shape = Lights[LightIndex];
        const f32 Depth = -Shape.ViewCenter.z;
        const f32 DepthReach = ReachOf(Shape).z;
        if (!(DepthReach > 0.0f) || Depth + DepthReach < Near || Depth - DepthReach > Far) {
            continue;
        }
        const u32 LastSlice = DepthToSlice(Out, Grid.Slices, Depth + DepthReach);
        for (u32 Slice = DepthToSlice(Out, Grid.Slices, Depth - DepthReach); Slice <= LastSlice; ++Slice) {
            AddLightToSlice(Grid, Shape, LightIndex, Slice, Out);
        }
    }
    PackClusterLists(ClusterCount, Out);
}

}  // namespace

void BuildLightClusters(
    const LightClusterGrid& Grid,
    const LightClusterView& View,
    std::span<const LightClusterSphere> Lights,
    LightClusterResult& Out
) {
    BuildClusters(Grid, View, Lights, Out);
}

void BuildBoxClusters(
    const LightClusterGrid& Grid,
    const LightClusterView& View,
    std::span<const LightClusterBox> Boxes,
    LightClusterResult& Out
) {
    BuildClusters(Grid, View, Boxes, Out);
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
