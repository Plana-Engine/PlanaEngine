#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "plana/render/MeshLod.h"

TEST_CASE("Mesh LOD uses the distance to a submesh's bounds, not its centre", "[render][lod]") {
    using plana::render::MeshLodDistance;
    using plana::render::SelectMeshLod;

    // A 60 m town ground whose centre is 30 m away: the camera stands on it, so it must stay at LOD0.
    const plana::core::Vec3 GroundCenter{30.0f, -1.0f, 0.0f};
    CHECK(MeshLodDistance(GroundCenter, 60.0f) == 0.0f);
    CHECK(SelectMeshLod(MeshLodDistance(GroundCenter, 60.0f), 1.0f, 4u) == 0u);
    // Distance to the centre alone would have picked LOD2.
    CHECK(SelectMeshLod(30.0f, 1.0f, 4u) == 2u);

    // A small prop keeps the old behaviour: 0.5 m radius, 50 m away -> LOD3.
    const plana::core::Vec3 PropCenter{0.0f, 0.0f, 50.0f};
    CHECK(MeshLodDistance(PropCenter, 0.5f) == Catch::Approx(49.5f));
    CHECK(SelectMeshLod(MeshLodDistance(PropCenter, 0.5f), 1.0f, 4u) == 3u);

    // Thresholds, LodBias and LodCount clamping.
    CHECK(SelectMeshLod(12.9f, 1.0f, 4u) == 0u);
    CHECK(SelectMeshLod(13.0f, 1.0f, 4u) == 1u);
    CHECK(SelectMeshLod(26.0f, 1.0f, 4u) == 2u);
    CHECK(SelectMeshLod(26.0f, 2.0f, 4u) == 1u);
    CHECK(SelectMeshLod(100.0f, 1.0f, 2u) == 1u);
    CHECK(SelectMeshLod(100.0f, 1.0f, 1u) == 0u);
}
