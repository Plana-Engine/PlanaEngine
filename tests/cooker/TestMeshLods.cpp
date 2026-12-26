#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "plana/core/Types.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/GltfCooker.h"

using namespace plana;

namespace {

constexpr u32 GridSide = 17u;

// A flat square of one meter that the simplifier can reduce to a few triangles.
[[nodiscard]] cooker::RawMeshCookInput FlatGrid() {
    cooker::RawMeshCookInput Mesh;
    for (u32 Row = 0; Row < GridSide; ++Row) {
        for (u32 Column = 0; Column < GridSide; ++Column) {
            const f32 X = static_cast<f32>(Column) / static_cast<f32>(GridSide - 1u);
            const f32 Z = static_cast<f32>(Row) / static_cast<f32>(GridSide - 1u);
            Mesh.Vertices.push_back(asset::PbrStaticVertex{.Position = {X, 0.0f, Z}, .Uv0 = {X, Z}});
            if (Row + 1u < GridSide && Column + 1u < GridSide) {
                const u32 First = Row * GridSide + Column;
                for (const u32 Corner : {0u, GridSide, 1u, 1u, GridSide, GridSide + 1u}) {
                    Mesh.Indices.push_back(First + Corner);
                }
            }
        }
    }
    return Mesh;
}

[[nodiscard]] asset::MeshLodSliceBinary CoarsestLevel(const cooker::RawMeshCookInput& Mesh) {
    const core::Result<cooker::CookedMesh> Cooked = cooker::CookMeshData(Mesh, core::Uuid{});
    REQUIRE(Cooked);
    const asset::SubmeshBinaryDescription& Sub = Cooked->Submeshes.front();
    return Sub.Lods[Sub.LodCount - 1u];
}

}  // namespace

TEST_CASE("The error of a mesh level counts light and texture that change on a flat side", "[cooker][lod]") {
    CHECK(CoarsestLevel(FlatGrid()).IndexCount <= FlatGrid().Indices.size() / 8u);
    CHECK(CoarsestLevel(FlatGrid()).SimplifyErrorRelative < 0.001f);

    cooker::RawMeshCookInput Rounded = FlatGrid();
    for (asset::PbrStaticVertex& Vertex : Rounded.Vertices) {
        const f32 Angle = std::sin(Vertex.Position[0] * 12.0f) * std::sin(Vertex.Position[2] * 12.0f);
        Vertex.Normal = {std::sin(Angle), std::cos(Angle), 0.0f};
    }
    CHECK(CoarsestLevel(Rounded).SimplifyErrorRelative > 0.01f);

    cooker::RawMeshCookInput Warped = FlatGrid();
    for (asset::PbrStaticVertex& Vertex : Warped.Vertices) {
        Vertex.Uv0[0] += 0.3f * std::sin(Vertex.Position[0] * 12.0f) * std::sin(Vertex.Position[2] * 12.0f);
    }
    CHECK(CoarsestLevel(Warped).SimplifyErrorRelative > 0.01f);
}

TEST_CASE("Every level halves a mesh whose texture coordinates all lie on one point", "[cooker][lod]") {
    cooker::RawMeshCookInput FlatColor = FlatGrid();
    // Bent, so that the simplifier has to weigh errors.
    for (asset::PbrStaticVertex& Vertex : FlatColor.Vertices) {
        Vertex.Position[1] = 0.05f * std::sin(Vertex.Position[0] * 3.0f) * std::sin(Vertex.Position[2] * 3.0f);
        Vertex.Uv0 = {0.3f, 0.7f};
    }
    const core::Result<cooker::CookedMesh> Cooked = cooker::CookMeshData(FlatColor, core::Uuid{});
    REQUIRE(Cooked);
    const asset::SubmeshBinaryDescription& Sub = Cooked->Submeshes.front();
    REQUIRE(Sub.LodCount == asset::MaxMeshLods);
    for (u32 Level = 1; Level < Sub.LodCount; ++Level) {
        INFO("level " << Level);
        CHECK(Sub.Lods[Level].IndexCount <= Sub.Lods[0].IndexCount >> Level);
        CHECK(Sub.Lods[Level].SimplifyErrorRelative < 0.02f);
    }
}

TEST_CASE("Mesh levels keep every vertex that a morph target moves", "[cooker][lod]") {
    cooker::RawMeshCookInput Face = FlatGrid();
    Face.VertexFlags = asset::MeshVertexFlags::HasMorphTargets;
    Face.MorphTargetNames = {"smile"};
    Face.DefaultMorphWeights = {0.0f};
    // Four columns of vertices move, so the three columns of squares between them stay whole.
    for (const asset::PbrStaticVertex& Vertex : Face.Vertices) {
        const bool Moves = Vertex.Position[0] > 0.2f && Vertex.Position[0] < 0.5f;
        Face.MorphDeltas.push_back(asset::MorphDeltaVertexBinary{.DeltaPosition = {0.0f, Moves ? 0.1f : 0.0f, 0.0f}});
    }
    CHECK(CoarsestLevel(Face).IndexCount >= 3u * (GridSide - 1u) * 6u);
    CHECK(CoarsestLevel(Face).IndexCount < Face.Indices.size());
}
#endif
