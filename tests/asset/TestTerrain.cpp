#include "TestTerrain.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <numeric>

#include "plana/asset/Terrain.h"

using namespace plana;

TEST_CASE("A terrain only splits into whole tiles", "[asset][terrain]") {
    asset::TerrainHeaderBinaryDescription Header = test::MakeHills().Header;
    CHECK(asset::CheckTerrainHeader(Header));
    CHECK(asset::CountTerrainTiles(Header) == core::UVec2{1u, 2u});

    Header.SampleCountX = 64u;
    CHECK_FALSE(asset::CheckTerrainHeader(Header));
    Header.SampleCountX = 65u;
    Header.HighestM = Header.LowestM;
    CHECK_FALSE(asset::CheckTerrainHeader(Header));
}

TEST_CASE("A sample of a terrain lies on its corners and between them", "[asset][terrain]") {
    const asset::TerrainAssetData Hills = test::MakeHills();

    const core::Vec3 Corner = asset::TerrainCornerM(Hills, 10u, 20u);
    CHECK(Corner.x == Catch::Approx(-22.0f));
    CHECK(Corner.z == Catch::Approx(-44.0f));
    const asset::TerrainSample OnCorner = test::SampleOnTerrain(Hills, {Corner.x, Corner.z});
    CHECK(OnCorner.HeightM == Catch::Approx(Corner.y));

    const core::Vec3 Opposite = asset::TerrainCornerM(Hills, 11u, 21u);
    const asset::TerrainSample OnDiagonal = test::SampleOnTerrain(Hills, {Corner.x + 0.5f, Corner.z + 0.5f});
    CHECK(OnDiagonal.HeightM == Catch::Approx(0.5f * (Corner.y + Opposite.y)));
    CHECK(glm::length(OnDiagonal.Normal) == Catch::Approx(1.0f));
    const f32 Sum = std::accumulate(OnDiagonal.LayerWeights.begin(), OnDiagonal.LayerWeights.end(), 0.0f);
    CHECK(Sum == Catch::Approx(1.0f));

    CHECK(asset::SampleTerrain(Hills, {32.0f, 64.0f}));
    CHECK_FALSE(asset::SampleTerrain(Hills, {32.1f, 0.0f}));
}
