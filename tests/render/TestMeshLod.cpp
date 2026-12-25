#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "plana/core/Math.h"
#include "plana/render/MeshLod.h"

using namespace plana;

TEST_CASE("Mesh LOD uses the distance to a submesh's bounds, not its centre", "[render][lod]") {
    CHECK(render::MeshLodDistance(core::Vec3{30.0f, -1.0f, 0.0f}, 60.0f) == 0.0f);
    CHECK(render::MeshLodDistance(core::Vec3{0.0f, 0.0f, 50.0f}, 0.5f) == Catch::Approx(49.5f));
}

TEST_CASE("Mesh LOD is the coarsest level whose error stays within the allowed one", "[render][lod]") {
    const std::array<render::GpuLodDrawRange, 3> Levels = {
        render::GpuLodDrawRange{.SimplifyErrorM = 0.0f},
        render::GpuLodDrawRange{.SimplifyErrorM = 0.01f},
        render::GpuLodDrawRange{.SimplifyErrorM = 0.04f}
    };
    CHECK(render::SelectMeshLod(Levels, 0.0f) == 0u);
    CHECK(render::SelectMeshLod(Levels, 0.009f) == 0u);
    CHECK(render::SelectMeshLod(Levels, 0.01f) == 1u);
    CHECK(render::SelectMeshLod(Levels, 0.05f) == 2u);
    CHECK(render::SelectMeshLod(std::span(Levels).first(1), 1.0f) == 0u);
}

TEST_CASE("A pixel covers more of the world the farther it looks and the fewer there are", "[render][lod]") {
    // 45 degrees up and down: the view is twice as high as it is far.
    const render::ViewShape Perspective{.HalfSlope = core::Vec2{1.0f, 1.0f}};
    CHECK(render::PixelSizeM(Perspective, 1000.0f, 10.0f) == Catch::Approx(0.02f));
    CHECK(render::PixelSizeM(Perspective, 500.0f, 10.0f) == Catch::Approx(0.04f));
    CHECK(render::PixelSizeM(Perspective, 1000.0f, 0.0f) == 0.0f);

    const render::ViewShape Orthographic{.HalfOffset = core::Vec2{5.0f, 5.0f}};
    CHECK(render::PixelSizeM(Orthographic, 1000.0f, 10.0f) == Catch::Approx(0.01f));
    CHECK(render::PixelSizeM(Orthographic, 1000.0f, 80.0f) == Catch::Approx(0.01f));
}
