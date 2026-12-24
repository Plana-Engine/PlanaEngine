#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <random>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/render/LightClusters.h"

namespace {

using namespace plana;

[[nodiscard]] render::LightClusterView PerspectiveView(f32 HalfSlopeY, f32 Aspect, f32 Near, f32 Far) {
    return render::LightClusterView{
        .Shape = render::ViewShape{.HalfSlope = core::Vec2{HalfSlopeY * Aspect, HalfSlopeY}},
        .NearPlane = Near,
        .FarPlane = Far,
    };
}

[[nodiscard]] bool ClusterHasLight(const render::LightClusterResult& Result, u32 Cluster, u32 Light) {
    const u32 Offset = Result.ClusterOffsetCount[static_cast<usize>(Cluster) * 2u];
    const u32 Count = Result.ClusterOffsetCount[(static_cast<usize>(Cluster) * 2u) + 1u];
    for (u32 Item = 0; Item < Count; ++Item) {
        if (Result.LightIndices[Offset + Item] == Light) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool ClusterOfViewPoint(
    const render::LightClusterGrid& Grid,
    const render::LightClusterView& View,
    const render::LightClusterResult& Result,
    const core::Vec3& Point,
    u32& OutCluster
) {
    const f32 Depth = -Point.z;
    if (Depth < View.NearPlane || Depth > View.FarPlane) {
        return false;
    }
    const core::Vec2 Half = View.Shape.HalfExtentAt(Depth);
    const f32 NdcX = Point.x / Half.x;
    const f32 NdcY = Point.y / Half.y;
    if (std::abs(NdcX) >= 1.0f || std::abs(NdcY) >= 1.0f) {
        return false;
    }
    OutCluster = render::ComputeLightClusterIndex(Grid, Result, (NdcX * 0.5f) + 0.5f, 0.5f - (NdcY * 0.5f), Depth);
    return true;
}

[[nodiscard]] std::vector<std::vector<u32>> ReferenceBin(
    const render::LightClusterGrid& Grid,
    const render::LightClusterView& View,
    const render::LightClusterResult& Built,
    std::span<const render::LightClusterSphere> Lights
) {
    std::vector<std::vector<u32>> Clusters(Grid.GetClusterCount());
    const auto SliceDepth = [&](u32 Slice) {
        const f32 T = static_cast<f32>(Slice) / static_cast<f32>(Grid.Slices);
        return View.NearPlane * std::pow(View.FarPlane / View.NearPlane, T);
    };
    const auto Span = [](f32 Ndc0, f32 Ndc1, f32 HalfAtNear, f32 HalfAtFar, f32& OutMin, f32& OutMax) {
        OutMin = std::min({Ndc0 * HalfAtNear, Ndc0 * HalfAtFar, Ndc1 * HalfAtNear, Ndc1 * HalfAtFar});
        OutMax = std::max({Ndc0 * HalfAtNear, Ndc0 * HalfAtFar, Ndc1 * HalfAtNear, Ndc1 * HalfAtFar});
    };
    const auto ToSlice = [&](f32 Depth) {
        const f32 SliceF = (std::log(std::max(Depth, 1.0e-4f)) * Built.ZScale) + Built.ZBias;
        return static_cast<u32>(std::clamp(SliceF, 0.0f, static_cast<f32>(Grid.Slices - 1u)));
    };
    for (u32 Light = 0; Light < static_cast<u32>(Lights.size()); ++Light) {
        const render::LightClusterSphere& Sphere = Lights[Light];
        const f32 Depth = -Sphere.ViewCenter.z;
        if (!(Sphere.Radius > 0.0f) || Depth + Sphere.Radius < View.NearPlane ||
            Depth - Sphere.Radius > View.FarPlane) {
            continue;
        }
        for (u32 Slice = ToSlice(Depth - Sphere.Radius); Slice <= ToSlice(Depth + Sphere.Radius); ++Slice) {
            const f32 Near = SliceDepth(Slice);
            const f32 Far = SliceDepth(Slice + 1u);
            const core::Vec2 HalfAtNear = View.Shape.HalfExtentAt(Near);
            const core::Vec2 HalfAtFar = View.Shape.HalfExtentAt(Far);
            for (u32 TileY = 0; TileY < Grid.TilesY; ++TileY) {
                for (u32 TileX = 0; TileX < Grid.TilesX; ++TileX) {
                    core::Vec3 Min{0.0f, 0.0f, -Far};
                    core::Vec3 Max{0.0f, 0.0f, -Near};
                    Span(
                        1.0f - (2.0f * static_cast<f32>(TileY + 1u) / static_cast<f32>(Grid.TilesY)),
                        1.0f - (2.0f * static_cast<f32>(TileY) / static_cast<f32>(Grid.TilesY)),
                        HalfAtNear.y,
                        HalfAtFar.y,
                        Min.y,
                        Max.y
                    );
                    Span(
                        -1.0f + (2.0f * static_cast<f32>(TileX) / static_cast<f32>(Grid.TilesX)),
                        -1.0f + (2.0f * static_cast<f32>(TileX + 1u) / static_cast<f32>(Grid.TilesX)),
                        HalfAtNear.x,
                        HalfAtFar.x,
                        Min.x,
                        Max.x
                    );
                    const core::Vec3 Delta = Sphere.ViewCenter - glm::clamp(Sphere.ViewCenter, Min, Max);
                    if (glm::dot(Delta, Delta) <= Sphere.Radius * Sphere.Radius) {
                        Clusters[(((Slice * Grid.TilesY) + TileY) * Grid.TilesX) + TileX].push_back(Light);
                    }
                }
            }
        }
    }
    return Clusters;
}

[[nodiscard]] std::vector<render::LightClusterSphere> MakeRandomLights(u32 Count, u32 Seed) {
    std::mt19937 RandomEngine(Seed);  // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<f32> Unit(-1.0f, 1.0f);
    std::vector<render::LightClusterSphere> Lights;
    for (u32 Index = 0; Index < Count; ++Index) {
        const f32 Depth = -2.0f + ((Unit(RandomEngine) + 1.0f) * 40.0f);
        Lights.push_back(
            render::LightClusterSphere{
                .ViewCenter = core::Vec3{Unit(RandomEngine) * 40.0f, Unit(RandomEngine) * 25.0f, -Depth},
                .Radius = 0.05f + ((Unit(RandomEngine) + 1.0f) * 6.0f),
            }
        );
    }
    return Lights;
}

}  // namespace

TEST_CASE("Light clusters bin a point light only where it reaches", "[render][lights]") {
    const render::LightClusterGrid Grid{};
    const render::LightClusterView View = PerspectiveView(0.5f, 16.0f / 9.0f, 0.1f, 200.0f);
    render::LightClusterResult Result;

    render::BuildLightClusters(Grid, View, {}, Result);
    REQUIRE(Result.ClusterOffsetCount.size() == static_cast<usize>(Grid.GetClusterCount()) * 2u);
    CHECK(Result.LightIndices.empty());
    CHECK(Result.Stats.NonEmptyClusters == 0u);

    const std::vector<render::LightClusterSphere> Lights = {
        {.ViewCenter = core::Vec3{0.0f, 0.0f, -5.0f}, .Radius = 1.0f},
        {.ViewCenter = core::Vec3{0.0f, 0.0f, 5.0f}, .Radius = 1.0f},
    };
    render::BuildLightClusters(Grid, View, Lights, Result);
    CHECK(Result.Stats.LightCount == 2u);
    CHECK(Result.Stats.NonEmptyClusters > 0u);
    CHECK(Result.Stats.MaxLightsPerCluster == 1u);
    CHECK(Result.Stats.DroppedIndices == 0u);
    CHECK(std::ranges::find(Result.LightIndices, 1u) == Result.LightIndices.end());

    const u32 Center = render::ComputeLightClusterIndex(Grid, Result, 0.5f, 0.5f, 5.0f);
    CHECK(ClusterHasLight(Result, Center, 0u));
    const u32 FarCenter = render::ComputeLightClusterIndex(Grid, Result, 0.5f, 0.5f, 60.0f);
    CHECK_FALSE(ClusterHasLight(Result, FarCenter, 0u));
    const u32 Corner = render::ComputeLightClusterIndex(Grid, Result, 0.02f, 0.02f, 5.0f);
    CHECK_FALSE(ClusterHasLight(Result, Corner, 0u));
}

TEST_CASE("Light clusters cap the lights per cluster and keep them in input order", "[render][lights]") {
    render::LightClusterGrid Grid{};
    Grid.MaxLightsPerCluster = 3;
    const render::LightClusterView View{};
    std::vector<render::LightClusterSphere> Lights(5, {.ViewCenter = core::Vec3{0.0f, 0.0f, -4.0f}, .Radius = 0.5f});
    render::LightClusterResult Result;
    render::BuildLightClusters(Grid, View, Lights, Result);
    CHECK(Result.Stats.MaxLightsPerCluster == 3u);
    CHECK(Result.Stats.DroppedIndices > 0u);
    const u32 Center = render::ComputeLightClusterIndex(Grid, Result, 0.5f, 0.5f, 4.0f);
    const u32 Offset = Result.ClusterOffsetCount[static_cast<usize>(Center) * 2u];
    REQUIRE(Result.ClusterOffsetCount[(static_cast<usize>(Center) * 2u) + 1u] == 3u);
    CHECK(Result.LightIndices[Offset] == 0u);
    CHECK(Result.LightIndices[Offset + 1u] == 1u);
    CHECK(Result.LightIndices[Offset + 2u] == 2u);
}

TEST_CASE("Spot bounding spheres contain the cone", "[render][lights]") {
    const core::Vec3 Apex{1.0f, 2.0f, -3.0f};
    const core::Vec3 Direction = glm::normalize(core::Vec3{0.3f, -1.0f, 0.2f});
    for (const f32 AngleDeg : {5.0f, 25.0f, 44.0f, 60.0f, 85.0f}) {
        const f32 Angle = glm::radians(AngleDeg);
        const render::LightClusterSphere Sphere = render::ComputeSpotBoundingSphere(Apex, Direction, 6.0f, Angle);
        const core::Vec3 Side = glm::normalize(glm::cross(Direction, core::Vec3{1.0f, 0.0f, 0.0f}));
        const core::Vec3 Rim = Apex + (glm::normalize((Direction * std::cos(Angle)) + (Side * std::sin(Angle))) * 6.0f);
        INFO("angle " << AngleDeg);
        CHECK(glm::length(Apex - Sphere.ViewCenter) <= Sphere.Radius * 1.0001f + 1e-4f);
        CHECK(glm::length(Rim - Sphere.ViewCenter) <= Sphere.Radius * 1.0001f + 1e-4f);
        CHECK(glm::length((Apex + Direction * 6.0f) - Sphere.ViewCenter) <= Sphere.Radius * 1.0001f + 1e-4f);
        CHECK(Sphere.Radius <= 6.0f * 1.0001f);
    }
}

TEST_CASE("Every point inside a light's sphere finds the light in its cluster", "[render][lights]") {
    const render::LightClusterGrid Grid{};
    const bool Orthographic = GENERATE(false, true);
    INFO("orthographic " << Orthographic);
    const render::LightClusterView View = Orthographic
        ? render::LightClusterView{
              .Shape = render::ViewShape{.HalfOffset = core::Vec2{24.0f, 18.0f}},
              .NearPlane = 0.1f,
              .FarPlane = 300.0f,
          }
        : PerspectiveView(0.47f, 4.0f / 3.0f, 0.1f, 300.0f);
    std::mt19937 RandomEngine(0x4D37u);  // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<f32> Unit(-1.0f, 1.0f);
    std::vector<render::LightClusterSphere> Lights;
    for (u32 Index = 0; Index < 120u; ++Index) {
        const f32 Depth = 0.5f + ((Unit(RandomEngine) + 1.0f) * 30.0f);
        Lights.push_back(
            render::LightClusterSphere{
                .ViewCenter = core::Vec3{Unit(RandomEngine) * Depth * 0.6f, Unit(RandomEngine) * Depth * 0.45f, -Depth},
                .Radius = 0.3f + ((Unit(RandomEngine) + 1.0f) * 3.0f),
            }
        );
    }
    render::LightClusterResult Result;
    render::BuildLightClusters(Grid, View, Lights, Result);
    REQUIRE(Result.Stats.DroppedIndices == 0u);

    u32 Checked = 0;
    for (u32 Light = 0; Light < static_cast<u32>(Lights.size()); ++Light) {
        for (u32 Sample = 0; Sample < 64u; ++Sample) {
            core::Vec3 Offset{Unit(RandomEngine), Unit(RandomEngine), Unit(RandomEngine)};
            if (glm::dot(Offset, Offset) > 1.0f) {
                continue;
            }
            const core::Vec3 Point = Lights[Light].ViewCenter + (Offset * (Lights[Light].Radius * 0.999f));
            u32 Cluster = 0;
            if (!ClusterOfViewPoint(Grid, View, Result, Point, Cluster)) {
                continue;
            }
            ++Checked;
            INFO("light " << Light << " point " << Point.x << "," << Point.y << "," << Point.z);
            REQUIRE(ClusterHasLight(Result, Cluster, Light));
        }
    }
    CHECK(Checked > 1000u);
    CHECK(Result.Stats.AverageLightsPerNonEmptyCluster >= 1.0f);
}

TEST_CASE("Every point inside a flat turned box finds the box in its cluster", "[render][decals]") {
    const render::LightClusterGrid Grid{.MaxLightsPerCluster = 256};
    const render::LightClusterView View = PerspectiveView(0.47f, 4.0f / 3.0f, 0.1f, 300.0f);
    std::mt19937 RandomEngine(0x4D37u);  // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<f32> Unit(-1.0f, 1.0f);
    std::vector<render::LightClusterBox> Boxes;
    std::vector<render::LightClusterSphere> Spheres;
    for (u32 Index = 0; Index < 120u; ++Index) {
        const f32 Depth = 0.5f + ((Unit(RandomEngine) + 1.0f) * 30.0f);
        const core::Mat3 Turn(
            core::Quat(core::Vec3{Unit(RandomEngine), Unit(RandomEngine), Unit(RandomEngine)} * 3.0f)
        );
        const core::Vec3 HalfExtents{1.5f, 0.8f, 0.08f};
        const core::Vec3 Center{Unit(RandomEngine) * Depth * 0.6f, Unit(RandomEngine) * Depth * 0.45f, -Depth};
        Boxes.push_back(
            render::LightClusterBox{
                .ViewCenter = Center,
                .ViewHalfAxes = {Turn[0] * HalfExtents.x, Turn[1] * HalfExtents.y, Turn[2] * HalfExtents.z},
            }
        );
        Spheres.push_back(render::LightClusterSphere{.ViewCenter = Center, .Radius = glm::length(HalfExtents)});
    }
    render::LightClusterResult Result;
    render::BuildBoxClusters(Grid, View, Boxes, Result);
    REQUIRE(Result.Stats.DroppedIndices == 0u);

    u32 Checked = 0;
    for (u32 Index = 0; Index < static_cast<u32>(Boxes.size()); ++Index) {
        const render::LightClusterBox& Box = Boxes[Index];
        for (u32 Sample = 0; Sample < 64u; ++Sample) {
            const core::Vec3 Point = Box.ViewCenter + (Box.ViewHalfAxes[0] * Unit(RandomEngine)) +
                (Box.ViewHalfAxes[1] * Unit(RandomEngine)) + (Box.ViewHalfAxes[2] * Unit(RandomEngine));
            u32 Cluster = 0;
            if (!ClusterOfViewPoint(Grid, View, Result, Point, Cluster)) {
                continue;
            }
            ++Checked;
            INFO("box " << Index << " point " << Point.x << "," << Point.y << "," << Point.z);
            REQUIRE(ClusterHasLight(Result, Cluster, Index));
        }
    }
    CHECK(Checked > 1000u);

    render::LightClusterResult OfSpheres;
    render::BuildLightClusters(Grid, View, Spheres, OfSpheres);
    INFO("boxes " << Result.Stats.TotalIndices << ", spheres around them " << OfSpheres.Stats.TotalIndices);
    CHECK(Result.Stats.TotalIndices * 2u < OfSpheres.Stats.TotalIndices);
}

TEST_CASE("Light clusters match a full tile scan exactly and reuse their storage", "[render][lights]") {
    const render::LightClusterGrid Grid{};
    const render::LightClusterView View = PerspectiveView(0.55f, 16.0f / 9.0f, 0.1f, 250.0f);
    render::LightClusterResult Result;
    const std::vector<render::LightClusterSphere> First = MakeRandomLights(200u, 0x4D38u);
    render::BuildLightClusters(Grid, View, First, Result);
    REQUIRE(Result.Stats.DroppedIndices == 0u);
    const std::vector<std::vector<u32>> Expected = ReferenceBin(Grid, View, Result, First);
    for (u32 Cluster = 0; Cluster < Grid.GetClusterCount(); ++Cluster) {
        const u32 Offset = Result.ClusterOffsetCount[static_cast<usize>(Cluster) * 2u];
        const u32 Count = Result.ClusterOffsetCount[(static_cast<usize>(Cluster) * 2u) + 1u];
        const std::vector<u32> Got(Result.LightIndices.begin() + Offset, Result.LightIndices.begin() + Offset + Count);
        INFO("cluster " << Cluster);
        REQUIRE(Got == Expected[Cluster]);
    }

    const u32* const Pairs = Result.Scratch.PairCluster.data();
    const u32* const Counts = Result.Scratch.Counts.data();
    const f32* const Columns = Result.Scratch.ColumnX.data();
    const u32* const Indices = Result.LightIndices.data();
    const std::vector<render::LightClusterSphere> Second = MakeRandomLights(150u, 0x4D39u);
    const render::LightClusterResult Before = Result;
    render::BuildLightClusters(Grid, View, std::span(Second).first(100u), Result);
    CHECK(Result.Stats.TotalIndices <= Before.Stats.TotalIndices);
    CHECK(Result.Scratch.PairCluster.data() == Pairs);
    CHECK(Result.Scratch.Counts.data() == Counts);
    CHECK(Result.Scratch.ColumnX.data() == Columns);
    CHECK(Result.LightIndices.data() == Indices);
}
