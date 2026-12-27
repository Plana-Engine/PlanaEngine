#include <catch2/catch_test_macros.hpp>

#include "plana/core/Types.h"

#if defined(PLANA_HAS_COOKER)
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/cooker/GltfCooker.h"

using namespace plana;

namespace {

[[nodiscard]] asset::PbrStaticVertex GroundVertex(core::Vec2 PositionXz, core::Vec2 Uv) {
    return {.Position = {PositionXz.x, 0.0f, PositionXz.y}, .Normal = {0.0f, 1.0f, 0.0f}, .Uv0 = {Uv.x, Uv.y}};
}

[[nodiscard]] std::vector<asset::PbrStaticVertex> CookWithoutTangents(cooker::RawMeshCookInput Mesh) {
    Mesh.Submeshes = {{.IndexCount = static_cast<u32>(Mesh.Indices.size()), .NeedsTangents = true}};
    const core::Result<cooker::CookedMesh> Cooked = cooker::CookMeshData(Mesh, core::Uuid{}, false);
    REQUIRE(Cooked);
    const auto Directory = asset::ParseAssetContainerDirectory(Cooked->ContainerBytes);
    REQUIRE(Directory);
    const asset::AssetChunkEntry* const Chunk = asset::FindChunkEntry(Directory->Chunks, asset::ChunkVertexBase);
    REQUIRE(Chunk != nullptr);
    std::vector<asset::PbrStaticVertex> Vertices(Chunk->SizeBytes / sizeof(asset::PbrStaticVertex));
    std::memcpy(Vertices.data(), Cooked->ContainerBytes.data() + Chunk->OffsetBytes, Chunk->SizeBytes);
    return Vertices;
}

// Two triangles that share only the vertex at the origin, the texture of the second turned.
[[nodiscard]] cooker::RawMeshCookInput Bowtie(f32 TurnDegrees) {
    const f32 Turn = glm::radians(TurnDegrees);
    const auto TurnedUv = [Turn](core::Vec2 Position) {
        return core::Vec2{
            Position.x * std::cos(Turn) - Position.y * std::sin(Turn),
            Position.x * std::sin(Turn) + Position.y * std::cos(Turn)
        };
    };
    cooker::RawMeshCookInput Mesh;
    Mesh.Vertices = {
        GroundVertex({0.0f, 0.0f}, {0.0f, 0.0f}),
        GroundVertex({0.0f, 1.0f}, {0.0f, 1.0f}),
        GroundVertex({1.0f, 0.0f}, {1.0f, 0.0f}),
        GroundVertex({0.0f, -1.0f}, TurnedUv({0.0f, -1.0f})),
        GroundVertex({-1.0f, 0.0f}, TurnedUv({-1.0f, 0.0f})),
    };
    Mesh.Indices = {0u, 1u, 2u, 0u, 3u, 4u};
    return Mesh;
}

}  // namespace

TEST_CASE("Where a texture is mirrored, each side gets a tangent of its own", "[cooker]") {
    cooker::RawMeshCookInput Mirrored;
    Mirrored.Vertices = {
        GroundVertex({0.0f, 0.0f}, {0.0f, 0.0f}),
        GroundVertex({0.0f, 1.0f}, {0.0f, 1.0f}),
        GroundVertex({1.0f, 0.0f}, {1.0f, 0.0f}),
        GroundVertex({-1.0f, 0.0f}, {1.0f, 0.0f}),
    };
    Mirrored.Indices = {0u, 1u, 2u, 0u, 3u, 1u};
    const std::vector<asset::PbrStaticVertex> Vertices = CookWithoutTangents(Mirrored);
    REQUIRE(Vertices.size() == 6u);
    // On +X the texture's right is +X and its up is -Z.
    CHECK(std::ranges::count(Vertices, std::array{1.0f, 0.0f, 0.0f, 1.0f}, &asset::PbrStaticVertex::Tangent) == 3);
    CHECK(std::ranges::count(Vertices, std::array{-1.0f, 0.0f, 0.0f, -1.0f}, &asset::PbrStaticVertex::Tangent) == 3);
}

TEST_CASE("A vertex is split for tangents only where the texture turns enough to see", "[cooker]") {
    CHECK(CookWithoutTangents(Bowtie(2.0f)).size() == 5u);
    CHECK(CookWithoutTangents(Bowtie(20.0f)).size() == 6u);
}

TEST_CASE("A vertex without a normal still gets a unit tangent", "[cooker]") {
    cooker::RawMeshCookInput Mesh = Bowtie(0.0f);
    for (asset::PbrStaticVertex& Vertex : Mesh.Vertices) {
        Vertex.Normal = {};
    }
    for (const asset::PbrStaticVertex& Vertex : CookWithoutTangents(Mesh)) {
        const auto [X, Y, Z, W] = Vertex.Tangent;
        CHECK(std::abs(std::hypot(X, Y, Z) - 1.0f) < 1e-4f);
        CHECK(std::abs(W) == 1.0f);
    }
}
#endif
