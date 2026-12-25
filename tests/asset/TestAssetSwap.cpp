#include <array>
#include <catch2/catch_test_macros.hpp>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"

using namespace plana;

namespace {

struct SwapFixture {
    test::ScopedTemporaryDirectory Temporary{"plana_asset_swap"};
    platform::VirtualFileSystem Vfs;
    core::JobSystem Jobs;
    asset::AssetManager Assets;

    SwapFixture() {
        Vfs.Initialize({.CustomContentRoot = Temporary.Path.generic_string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Vfs, Jobs, {}));
    }
    ~SwapFixture() {
        Assets.Shutdown();
        Jobs.Shutdown();
        Vfs.Shutdown();
    }
    SwapFixture(const SwapFixture&) = delete;
    SwapFixture& operator=(const SwapFixture&) = delete;

    void WriteTriangles(const std::string& File, u32 Triangles) {
        const u32 Corners = Triangles * 3u;
        asset::MeshHeaderBinaryDescription Header{};
        Header.TotalVertexCount = Corners;
        Header.TotalIndexCount = Corners;
        Header.SubmeshCount = 1u;
        asset::SubmeshBinaryDescription Submesh{};
        Submesh.VertexCount = Corners;
        Submesh.Lods[0] = {.FirstIndex = 0u, .IndexCount = Corners, .SimplifyErrorRelative = 0.0f};
        const std::vector<asset::PbrStaticVertex> Vertices(Corners);
        std::vector<u32> Indices(Corners);
        std::ranges::iota(Indices, 0u);
        const std::array<asset::AssetChunkWriteInput, 4> Chunks = {{
            {.ChunkId = asset::ChunkMeshHeader, .Payload = core::BytesOf(Header)},
            {.ChunkId = asset::ChunkSubmeshTable, .Payload = core::BytesOf(Submesh)},
            {.ChunkId = asset::ChunkVertexBase, .Payload = core::BytesOfArray(Vertices)},
            {.ChunkId = asset::ChunkIndexU32, .Payload = core::BytesOfArray(Indices)},
        }};
        const core::Result<asset::SerializedAssetContainer> Container =
            asset::SerializeAssetContainer(asset::AssetKind::Mesh, core::Uuid::FromName(File), Chunks);
        REQUIRE(Container.has_value());
        REQUIRE(Vfs.WriteBytesAtomic("cooked/" + File, Container->Bytes));
    }

    void LoadRoutes(const core::Json& Routes) {
        const core::Json Manifest{{"schema_version", asset::AssetManifestSchemaVersion}, {"assets", Routes}};
        REQUIRE(Vfs.WriteTextAtomic("cooked/asset_manifest.json", core::ToCanonicalJsonText(Manifest)));
        REQUIRE(Assets.ReloadManifest("cooked/asset_manifest.json"));
    }

    [[nodiscard]] usize CountCorners(std::string_view Key) {
        const asset::MeshLease Lease = Assets.LoadMeshAsync(Key);
        const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get());
        return Mesh != nullptr ? Mesh->Vertices.size() : 0u;
    }
};

}  // namespace

TEST_CASE("A manifest reload swaps the assets in use whose cooked file changed", "[asset]") {
    SwapFixture Fixture;
    asset::AssetManager& Assets = Fixture.Assets;
    Fixture.WriteTriangles("one.passet", 1u);
    Fixture.WriteTriangles("two.passet", 2u);
    Fixture.WriteTriangles("other.passet", 5u);
    Fixture.LoadRoutes({
        {"engine://rock", "cooked/one.passet"},
        {"engine://rock/mesh_0", "cooked/one.passet"},
        {"engine://rock_copy", "cooked/one.passet"},
        {"engine://tree", "cooked/other.passet"},
    });
    const asset::MeshLease Rock = Assets.LoadMeshSync("engine://rock");
    const asset::MeshLease RockPart = Assets.LoadMeshSync("engine://rock/mesh_0");
    const asset::MeshLease RockCopy = Assets.LoadMeshSync("engine://rock_copy");
    const asset::MeshLease Tree = Assets.LoadMeshSync("engine://tree");
    REQUIRE(Fixture.CountCorners("engine://rock") == 3u);
    const asset::MeshAssetPtr OldRock = Assets.GetMesh(Rock.Get());
    const u64 Revision = Assets.GetManifestRevision();

    Fixture.LoadRoutes({
        {"engine://rock", "cooked/two.passet"},
        {"engine://rock/mesh_0", "cooked/two.passet"},
        {"engine://rock_copy", "cooked/one.passet"},
        {"engine://tree", "cooked/other.passet"},
    });

    CHECK(Assets.GetManifestRevision() > Revision);
    CHECK(Assets.GetState(Rock.Get()) == asset::AssetLoadState::Unloaded);
    CHECK(Assets.GetState(RockPart.Get()) == asset::AssetLoadState::Unloaded);
    CHECK(OldRock->Vertices.size() == 3u);
    CHECK(Fixture.CountCorners("engine://rock") == 6u);
    CHECK(Fixture.CountCorners("engine://rock/mesh_0") == 6u);
    const asset::MeshLease CopyAgain = Assets.LoadMeshSync("engine://rock_copy");
    CHECK(Assets.GetMesh(CopyAgain.Get())->Vertices.size() == 3u);
    CHECK(Assets.GetState(Tree.Get()) == asset::AssetLoadState::Ready);
}

TEST_CASE("A manifest reload leaves unused, unchanged and memory assets alone", "[asset]") {
    SwapFixture Fixture;
    asset::AssetManager& Assets = Fixture.Assets;
    Fixture.WriteTriangles("one.passet", 1u);
    Fixture.WriteTriangles("two.passet", 2u);
    Fixture.LoadRoutes({{"engine://rock", "cooked/one.passet"}, {"engine://made", "cooked/one.passet"}});
    const asset::MeshAssetHandle Unused = [&] {
        const asset::MeshLease Lease = Assets.LoadMeshSync("engine://rock");
        return Lease.Get();
    }();
    asset::MeshAssetData Made;
    Made.Vertices.resize(9u);
    const asset::MeshLease MadeLease = Assets.RegisterMemoryMesh("engine://made", std::move(Made));

    Fixture.LoadRoutes({{"engine://rock", "cooked/one.passet"}, {"engine://made", "cooked/two.passet"}});
    CHECK(Assets.GetState(Unused) == asset::AssetLoadState::Ready);
    CHECK(Assets.GetState(MadeLease.Get()) == asset::AssetLoadState::Ready);
    CHECK(Fixture.CountCorners("engine://made") == 9u);

    const std::optional<u64> LoadsBefore = Assets.Inspect()["completed_async_loads"].AsU64();
    Fixture.LoadRoutes({{"engine://rock", "cooked/two.passet"}, {"engine://made", "cooked/two.passet"}});
    CHECK(Assets.GetState(Unused) == asset::AssetLoadState::Unloaded);
    CHECK(Assets.Inspect()["completed_async_loads"].AsU64() == LoadsBefore);
}

TEST_CASE("A manifest reload drops the assets and models its manifest no longer names", "[asset]") {
    const test::ScopedConsoleSilence Silence;
    SwapFixture Fixture;
    asset::AssetManager& Assets = Fixture.Assets;
    Fixture.WriteTriangles("one.passet", 1u);
    Fixture.WriteTriangles("two.passet", 2u);
    Fixture.LoadRoutes({{"engine://rock/anim_old", "cooked/one.passet"}, {"engine://tree", "cooked/two.passet"}});
    const asset::MeshLease Old = Assets.LoadMeshSync("engine://rock/anim_old");
    const asset::MeshLease Tree = Assets.LoadMeshSync("engine://tree");
    REQUIRE(Assets.GetState(Old.Get()) == asset::AssetLoadState::Ready);

    // The old cooked file is still on disk.
    Fixture.LoadRoutes({{"engine://rock/anim_new", "cooked/one.passet"}, {"engine://tree", "cooked/two.passet"}});

    CHECK(Assets.GetState(Old.Get()) == asset::AssetLoadState::Unloaded);
    CHECK(Fixture.CountCorners("engine://rock/anim_old") == 0u);
    const asset::MeshLease New = Assets.LoadMeshSync("engine://rock/anim_new");
    CHECK(Assets.GetState(New.Get()) == asset::AssetLoadState::Ready);
    CHECK(Assets.GetState(Tree.Get()) == asset::AssetLoadState::Ready);
}

TEST_CASE("A manifest reload keeps what another manifest names", "[asset]") {
    SwapFixture Fixture;
    asset::AssetManager& Assets = Fixture.Assets;
    Fixture.WriteTriangles("one.passet", 1u);
    Fixture.LoadRoutes({{"engine://rock", "cooked/one.passet"}});
    const core::Json Other{
        {"schema_version", asset::AssetManifestSchemaVersion},
        {"assets", {{"engine://tree", "cooked/one.passet"}}},
    };
    REQUIRE(Fixture.Vfs.WriteTextAtomic("cooked/other_manifest.json", core::ToCanonicalJsonText(Other)));
    REQUIRE(Assets.ReloadManifest("cooked/other_manifest.json"));
    const asset::MeshLease Rock = Assets.LoadMeshSync("engine://rock");
    const asset::MeshLease Tree = Assets.LoadMeshSync("engine://tree");
    CHECK(Assets.GetState(Rock.Get()) == asset::AssetLoadState::Ready);
    CHECK(Assets.GetState(Tree.Get()) == asset::AssetLoadState::Ready);
}
