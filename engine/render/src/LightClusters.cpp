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
        .TanHalfFovY = View.TanHalfFovY,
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

    // View-space bounds of every cluster.
    std::vector<ClusterBounds> Bounds(ClusterCount);
    const f32 TanX = SafeView.TanHalfFovY * SafeView.AspectRatio;
    const f32 TanY = SafeView.TanHalfFovY;
    for (u32 Slice = 0; Slice < Grid.Slices; ++Slice) {
        const f32 SliceNear = SliceDepth(SafeView, Slice, Grid.Slices);
        const f32 SliceFar = SliceDepth(SafeView, Slice + 1u, Grid.Slices);
        for (u32 TileY = 0; TileY < Grid.TilesY; ++TileY) {
            // Tile row 0 is the top of the screen (view +Y).
            const f32 NdcTop = 1.0f - (2.0f * static_cast<f32>(TileY) / static_cast<f32>(Grid.TilesY));
            const f32 NdcBottom = 1.0f - (2.0f * static_cast<f32>(TileY + 1u) / static_cast<f32>(Grid.TilesY));
            f32 MinY = 0.0f;
            f32 MaxY = 0.0f;
            SpanRange(NdcBottom, NdcTop, SliceNear, SliceFar, TanY, MinY, MaxY);
            for (u32 TileX = 0; TileX < Grid.TilesX; ++TileX) {
                const f32 NdcLeft = -1.0f + (2.0f * static_cast<f32>(TileX) / static_cast<f32>(Grid.TilesX));
                const f32 NdcRight = -1.0f + (2.0f * static_cast<f32>(TileX + 1u) / static_cast<f32>(Grid.TilesX));
                f32 MinX = 0.0f;
                f32 MaxX = 0.0f;
                SpanRange(NdcLeft, NdcRight, SliceNear, SliceFar, TanX, MinX, MaxX);
                const u32 Index = (((Slice * Grid.TilesY) + TileY) * Grid.TilesX) + TileX;
                Bounds[Index] = ClusterBounds{
                    .Min = core::Vec3{MinX, MinY, -SliceFar},
                    .Max = core::Vec3{MaxX, MaxY, -SliceNear},
                };
            }
        }
    }

    // Pass 1: (cluster, light) pairs in light order; pass 2: counting sort by cluster keeps lights ascending.
    std::vector<u32> PairCluster;
    std::vector<u32> PairLight;
    std::vector<u32> Counts(ClusterCount, 0u);
    for (u32 LightIndex = 0; LightIndex < static_cast<u32>(Lights.size()); ++LightIndex) {
        const LightClusterSphere& Sphere = Lights[LightIndex];
        if (!(Sphere.Radius > 0.0f)) {
            continue;
        }
        const f32 Depth = -Sphere.ViewCenter.z;
        if (Depth + Sphere.Radius < Near || Depth - Sphere.Radius > Far) {
            continue;
        }
        const u32 FirstSlice = DepthToSlice(Out, Grid.Slices, Depth - Sphere.Radius);
        const u32 LastSlice = DepthToSlice(Out, Grid.Slices, Depth + Sphere.Radius);
        for (u32 Slice = FirstSlice; Slice <= LastSlice; ++Slice) {
            const u32 SliceBase = Slice * Grid.TilesY * Grid.TilesX;
            for (u32 Tile = 0; Tile < Grid.TilesY * Grid.TilesX; ++Tile) {
                const u32 Cluster = SliceBase + Tile;
                if (!SphereTouchesBox(Sphere, Bounds[Cluster])) {
                    continue;
                }
                if (Counts[Cluster] >= Grid.MaxLightsPerCluster) {
                    ++Out.Stats.DroppedIndices;
                    continue;
                }
                ++Counts[Cluster];
                PairCluster.push_back(Cluster);
                PairLight.push_back(LightIndex);
            }
        }
    }

    u32 Running = 0;
    for (u32 Cluster = 0; Cluster < ClusterCount; ++Cluster) {
        Out.ClusterOffsetCount[static_cast<usize>(Cluster) * 2u] = Running;
        Running += Counts[Cluster];
        if (Counts[Cluster] > 0u) {
            ++Out.Stats.NonEmptyClusters;
            Out.Stats.MaxLightsPerCluster = std::max(Out.Stats.MaxLightsPerCluster, Counts[Cluster]);
        }
    }
    Out.LightIndices.assign(Running, 0u);
    for (usize Pair = 0; Pair < PairCluster.size(); ++Pair) {
        const usize Slot = static_cast<usize>(PairCluster[Pair]) * 2u;
        Out.LightIndices[Out.ClusterOffsetCount[Slot] + Out.ClusterOffsetCount[Slot + 1u]] = PairLight[Pair];
        ++Out.ClusterOffsetCount[Slot + 1u];
    }
    Out.Stats.TotalIndices = Running;
    if (Out.Stats.NonEmptyClusters > 0u) {
        Out.Stats.AvgLightsPerNonEmptyCluster =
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
