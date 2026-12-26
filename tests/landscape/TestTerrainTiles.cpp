#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <span>

#include "GroundCoverPlacement.h"
#include "TerrainMesh.h"
#include "TestTerrain.h"
#include "plana/asset/Terrain.h"
#include "plana/core/Json.h"
#include "plana/landscape/LandscapeComponents.h"

using namespace plana;

namespace {

[[nodiscard]] core::Vec3 PositionOf(const asset::MeshAssetData& Mesh, u32 Index) {
    const std::array<f32, 3>& Position = Mesh.Vertices.at(Index).Position;
    return {Position[0], Position[1], Position[2]};
}

// The area seen from above, and how far the triangles that face up lie from the terrain at most.
struct Coverage {
    f32 AreaM2 = 0.0f;
    f32 FurthestM = 0.0f;
};

[[nodiscard]] Coverage MeasureLevel(
    const asset::TerrainAssetData& Terrain,
    const asset::MeshAssetData& Mesh,
    const asset::MeshLodSliceBinary& Lod
) {
    Coverage Found;
    const std::span<const u32> Indices = std::span(Mesh.Indices).subspan(Lod.FirstIndex, Lod.IndexCount);
    for (usize First = 0; First < Indices.size(); First += 3u) {
        const core::Vec3 A = PositionOf(Mesh, Indices[First]);
        const core::Vec3 B = PositionOf(Mesh, Indices[First + 1u]);
        const core::Vec3 C = PositionOf(Mesh, Indices[First + 2u]);
        const f32 AreaFromAbove = 0.5f * glm::cross(B - A, C - A).y;
        CHECK(AreaFromAbove >= -1.0e-3f);
        if (AreaFromAbove < 1.0e-3f) {
            continue;  // a skirt
        }
        Found.AreaM2 += AreaFromAbove;
        const core::Vec3 Middle = (A + B + C) / 3.0f;
        const asset::TerrainSample Sample = test::SampleOnTerrain(Terrain, {Middle.x, Middle.z});
        REQUIRE(std::isfinite(Sample.HeightM));
        Found.FurthestM = std::max(Found.FurthestM, std::abs(Sample.HeightM - Middle.y));
    }
    return Found;
}

}  // namespace

TEST_CASE("Every level of a terrain tile covers it and stays within its stated error", "[landscape][terrain]") {
    const asset::TerrainAssetData Hills = test::MakeHills();
    const asset::MeshAssetData Tile = render_extract::MakeTerrainTile(Hills, {0u, 1u}, "engine://test/ground");
    REQUIRE(Tile.Submeshes.size() == 1u);
    const asset::SubmeshBinaryDescription& Submesh = Tile.Submeshes.front();
    const f32 LongestSideM = Submesh.BoundsMax[0] - Submesh.BoundsMin[0];
    CHECK(LongestSideM == Catch::Approx(64.0f));

    f32 LastErrorM = -1.0f;
    for (const asset::MeshLodSliceBinary& Lod : Submesh.Lods) {
        const Coverage Level = MeasureLevel(Hills, Tile, Lod);
        const f32 ErrorM = Lod.SimplifyErrorRelative * LongestSideM;
        CHECK(Level.AreaM2 == Catch::Approx(64.0f * 64.0f));
        CHECK(Level.FurthestM <= ErrorM + 1.0e-3f);
        CHECK(ErrorM > LastErrorM);
        LastErrorM = ErrorM;
    }
}

TEST_CASE("Only the tiles around an edited corner count as changed", "[landscape][terrain]") {
    const asset::TerrainAssetData Before = test::MakeHills();
    asset::TerrainAssetData After = Before;
    const auto Edit = [&After](u32 X, u32 Z) {
        After.Heights[static_cast<usize>(Z) * After.Header.SampleCountX + X] ^= 0x100u;
    };
    Edit(30u, 30u);
    CHECK_FALSE(render_extract::IsSameTerrainTile(Before, After, {0u, 0u}));
    CHECK(render_extract::IsSameTerrainTile(Before, After, {0u, 1u}));

    // One cell from the edge between the two: the normals on the edge change in both.
    After = Before;
    Edit(30u, 63u);
    CHECK_FALSE(render_extract::IsSameTerrainTile(Before, After, {0u, 0u}));
    CHECK_FALSE(render_extract::IsSameTerrainTile(Before, After, {0u, 1u}));
}

TEST_CASE("Terrain layers keep their order and get tile sizes that repeat evenly", "[landscape][terrain]") {
    const core::Result<core::Json> Text = core::Json::Parse(
        R"([{"material_asset_path": "game://materials/grass", "tile_size_m": 3.0},
            {"material_asset_path": "game://materials/rock"}])"
    );
    REQUIRE(Text);
    const auto Layers = core::FieldCodec<std::vector<landscape::TerrainLayer>>::FromJson(*Text);
    REQUIRE(Layers);
    const asset::MaterialAssetData Material =
        render_extract::MakeTerrainMaterial(landscape::TerrainComponent{.Layers = *Layers}, "weights");
    CHECK(Material.LayerMaterialPaths[0] == "game://materials/grass");
    CHECK(Material.LayerMaterialPaths[1] == "game://materials/rock");
    CHECK(Material.LayerMaterialPaths[2].empty());
    CHECK(Material.Description.CustomParams[0] == Catch::Approx(256.0f / 85.0f));
    CHECK(Material.Description.CustomParams[1] == Catch::Approx(2.0f));
    CHECK_FALSE(core::FieldCodec<landscape::TerrainLayer>::FromJson(core::Json{{"tile_size_m", 2.0}}));
}

TEST_CASE("Ground cover stands on the terrain where its layers let them", "[landscape][terrain]") {
    const asset::TerrainAssetData Hills = test::MakeHills();
    // The entity stands 3 m above the terrain's origin and 5 m beside it.
    const render_extract::GroundUnderCover Ground{
        .Terrain = Hills,
        .CoverToTerrain = glm::translate(core::Mat4{1.0f}, core::Vec3{5.0f, 3.0f, 0.0f}),
    };
    landscape::GroundCoverComponent Cover{.SizeM = {40.0f, 40.0f}, .SpacingM = 0.5f, .MaxTiltDeg = {}};
    f32 Expected = 0.0f;
    for (const render_extract::GroundCoverCopy& Copy : render_extract::PlaceGroundCover(Cover, &Ground).Copies) {
        const asset::TerrainSample Sample = test::SampleOnTerrain(Hills, {Copy.Position.x + 5.0f, Copy.Position.z});
        Expected += Sample.Normal.y >= std::cos(glm::radians(25.0f)) ? Sample.LayerWeights[1] : 0.0f;
    }
    Cover.LayerDensityScale = {0.0f, 1.0f, 0.0f, 0.0f};
    Cover.MaxSlopeDeg = core::Degrees{25.0f};
    const render_extract::GroundCoverPlacement Placement = render_extract::PlaceGroundCover(Cover, &Ground);
    CHECK(static_cast<f32>(Placement.Copies.size()) == Catch::Approx(Expected).epsilon(0.1));

    usize OnFirstHalf = 0;
    for (const render_extract::GroundCoverCopy& Copy : Placement.Copies) {
        const asset::TerrainSample Sample = test::SampleOnTerrain(Hills, {Copy.Position.x + 5.0f, Copy.Position.z});
        REQUIRE(Copy.Position.y + 3.0f == Catch::Approx(Sample.HeightM).margin(1.0e-3));
        REQUIRE(Sample.Normal.y >= std::cos(glm::radians(25.0f)) - 1.0e-4f);
        REQUIRE(glm::dot(Copy.Rotation * core::Axis::Up, Sample.Normal) > 0.999f);
        OnFirstHalf += Copy.Position.x < 0.0f ? 1u : 0u;
    }
    CHECK(OnFirstHalf < Placement.Copies.size() / 2u);
    for (const render_extract::GroundCoverPatch& Patch : Placement.Patches) {
        const auto Copies = std::span(Placement.Copies).subspan(Patch.First, Patch.Count);
        CHECK(std::ranges::all_of(Copies, [&Patch](const render_extract::GroundCoverCopy& Copy) {
            return glm::distance(Copy.Position, Patch.Center) <= Patch.RadiusM + 1.0e-3f;
        }));
    }
}
