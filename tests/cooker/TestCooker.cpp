#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/IesProfile.h"
#include "plana/cooker/TextureCooker.h"
#endif

#if defined(PLANA_HAS_COOKER)
namespace {

void WriteJointSkinGltf(
    const std::filesystem::path& Directory,
    plana::u32 JointCount,
    bool Chained,
    bool SkinListsLastJointFirst = false
) {
    const auto LastJoint = static_cast<plana::u16>(JointCount - 1u);
    std::vector<plana::u8> Bin;
    const auto Append = [&Bin](const void* Data, std::size_t Size) {
        const auto* Bytes = static_cast<const plana::u8*>(Data);
        Bin.insert(Bin.end(), Bytes, Bytes + Size);
    };
    const std::array<float, 9> Positions{0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    Append(Positions.data(), sizeof(Positions));
    for (plana::i32 V = 0; V < 3; ++V) {
        const std::array<plana::u16, 4> Joints{LastJoint, 0u, 0u, 0u};
        Append(Joints.data(), sizeof(Joints));
    }
    for (plana::i32 V = 0; V < 3; ++V) {
        const std::array<float, 4> Weights{1.0f, 0.0f, 0.0f, 0.0f};
        Append(Weights.data(), sizeof(Weights));
    }
    const std::array<plana::u16, 4> Indices{0u, 1u, 2u, 0u};
    Append(Indices.data(), sizeof(Indices));
    {
        std::ofstream Out(Directory / "big.bin", std::ios::binary);
        Out.write(reinterpret_cast<const char*>(Bin.data()), static_cast<std::streamsize>(Bin.size()));
    }

    plana::core::Json Nodes = plana::core::Json::MakeArray();
    plana::core::Json SkinJoints = plana::core::Json::MakeArray();
    for (plana::u32 J = 0; J < JointCount; ++J) {
        plana::core::Json Node{{"name", "Joint" + std::to_string(J)}, {"translation", {0.0, 0.01, 0.0}}};
        if (Chained && J + 1u < JointCount) {
            Node["children"] = plana::core::Json::MakeArray({J + 1u});
        } else if (!Chained && J == 0u) {
            plana::core::Json Children = plana::core::Json::MakeArray();
            for (plana::u32 Child = 1u; Child < JointCount; ++Child) {
                Children.PushBack(Child);
            }
            Node["children"] = Children;
        }
        Nodes.PushBack(Node);
        SkinJoints.PushBack(SkinListsLastJointFirst ? JointCount - 1u - J : J);
    }
    Nodes.PushBack({{"name", "Body"}, {"mesh", 0}, {"skin", 0}});
    plana::core::Json Scene{{"nodes", {0, JointCount}}};
    const plana::core::Json Gltf{
        {"asset", {{"version", "2.0"}}},
        {"scene", 0},
        {"scenes", plana::core::Json::MakeArray({Scene})},
        {"nodes", Nodes},
        {"skins", plana::core::Json::MakeArray({plana::core::Json{{"joints", SkinJoints}}})},
        {"meshes",
         plana::core::Json::MakeArray({plana::core::Json{
             {"primitives",
              plana::core::Json::MakeArray({plana::core::Json{
                  {"attributes", {{"POSITION", 0}, {"JOINTS_0", 1}, {"WEIGHTS_0", 2}}},
                  {"indices", 3},
              }})},
         }})},
        {"buffers", plana::core::Json::MakeArray({plana::core::Json{{"uri", "big.bin"}, {"byteLength", Bin.size()}}})},
        {"bufferViews",
         {{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}},
          {{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 24}},
          {{"buffer", 0}, {"byteOffset", 60}, {"byteLength", 48}},
          {{"buffer", 0}, {"byteOffset", 108}, {"byteLength", 6}}}},
        {"accessors",
         {{{"bufferView", 0},
           {"componentType", 5126},
           {"count", 3},
           {"type", "VEC3"},
           {"min", {0.0, 0.0, 0.0}},
           {"max", {1.0, 1.0, 0.0}}},
          {{"bufferView", 1}, {"componentType", 5123}, {"count", 3}, {"type", "VEC4"}},
          {{"bufferView", 2}, {"componentType", 5126}, {"count", 3}, {"type", "VEC4"}},
          {{"bufferView", 3}, {"componentType", 5123}, {"count", 3}, {"type", "SCALAR"}}}},
    };
    {
        std::ofstream Out(Directory / "big.gltf");
        Out << plana::core::ToCompactJsonText(Gltf);
    }
}

void WriteMaterialExtensionsGltf(const std::filesystem::path& Directory) {
    std::vector<plana::u8> Bin;
    const std::array<float, 9> Positions{0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    const std::array<plana::u16, 4> Indices{0u, 1u, 2u, 0u};
    Bin.resize(sizeof(Positions) + sizeof(Indices));
    std::memcpy(Bin.data(), Positions.data(), sizeof(Positions));
    std::memcpy(Bin.data() + sizeof(Positions), Indices.data(), sizeof(Indices));
    {
        std::ofstream Out(Directory / "coat.bin", std::ios::binary);
        Out.write(reinterpret_cast<const char*>(Bin.data()), static_cast<std::streamsize>(Bin.size()));
    }
    const auto Primitive = [](plana::u32 Material) {
        return plana::core::Json{{"attributes", {{"POSITION", 0}}}, {"indices", 1}, {"material", Material}};
    };
    const plana::core::Json Gltf{
        {"asset", {{"version", "2.0"}}},
        {"extensionsUsed", {"KHR_materials_ior", "KHR_materials_specular", "KHR_materials_clearcoat"}},
        {"scene", 0},
        {"scenes", plana::core::Json::MakeArray({plana::core::Json{{"nodes", plana::core::Json::MakeArray({0})}}})},
        {"nodes", plana::core::Json::MakeArray({plana::core::Json{{"name", "Floor"}, {"mesh", 0}}})},
        {"materials",
         plana::core::Json::MakeArray(
             {plana::core::Json{
                  {"name", "WetTile"},
                  {"extensions",
                   {{"KHR_materials_ior", {{"ior", 1.33}}},
                    {"KHR_materials_specular", {{"specularFactor", 0.5}, {"specularColorFactor", {1.0, 0.5, 0.25}}}},
                    {"KHR_materials_clearcoat", {{"clearcoatFactor", 0.8}, {"clearcoatRoughnessFactor", 0.1}}}}},
              },
              plana::core::Json{{"name", "Plain"}}}
         )},
        {"meshes",
         plana::core::Json::MakeArray({plana::core::Json{
             {"primitives", plana::core::Json::MakeArray({Primitive(0u), Primitive(1u)})},
         }})},
        {"buffers", plana::core::Json::MakeArray({plana::core::Json{{"uri", "coat.bin"}, {"byteLength", Bin.size()}}})},
        {"bufferViews",
         {{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 36}},
          {{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 6}}}},
        {"accessors",
         {{{"bufferView", 0},
           {"componentType", 5126},
           {"count", 3},
           {"type", "VEC3"},
           {"min", {0.0, 0.0, 0.0}},
           {"max", {1.0, 1.0, 0.0}}},
          {{"bufferView", 1}, {"componentType", 5123}, {"count", 3}, {"type", "SCALAR"}}}},
    };
    std::ofstream Out(Directory / "coat.gltf");
    Out << plana::core::ToCompactJsonText(Gltf);
}

// Two square eyes, each with its iris in its own part of one picture.
void WriteTwoEyesGltf(const std::filesystem::path& Directory) {
    std::vector<float> Positions;
    std::vector<plana::u32> Indices;
    for (const float MiddleX : {-0.04f, 0.04f}) {
        const auto First = static_cast<plana::u32>(Positions.size() / 3u);
        for (const auto& [X, Y] : std::to_array<std::pair<float, float>>({{-1, -1}, {1, -1}, {1, 1}, {-1, 1}})) {
            Positions.insert(Positions.end(), {MiddleX + X * 0.01f, 1.4f + Y * 0.02f, 0.0f});
        }
        for (const plana::u32 Corner : {0u, 1u, 2u, 0u, 2u, 3u}) {
            Indices.push_back(First + Corner);
        }
    }
    const plana::usize PositionBytes = Positions.size() * sizeof(float);
    const plana::usize IndexBytes = Indices.size() * sizeof(plana::u32);
    {
        std::ofstream Out(Directory / "eyes.bin", std::ios::binary);
        Out.write(reinterpret_cast<const char*>(Positions.data()), static_cast<std::streamsize>(PositionBytes));
        Out.write(reinterpret_cast<const char*>(Indices.data()), static_cast<std::streamsize>(IndexBytes));
    }
    const plana::core::Json Primitive{{"attributes", {{"POSITION", 0}}}, {"indices", 1}, {"material", 0}};
    const plana::core::Json Buffer{{"uri", "eyes.bin"}, {"byteLength", PositionBytes + IndexBytes}};
    const plana::core::Json Gltf{
        {"asset", {{"version", "2.0"}}},
        {"scene", 0},
        {"scenes", plana::core::Json::MakeArray({plana::core::Json{{"nodes", plana::core::Json::MakeArray({0})}}})},
        {"nodes", plana::core::Json::MakeArray({plana::core::Json{{"name", "Eyes"}, {"mesh", 0}}})},
        {"materials", plana::core::Json::MakeArray({plana::core::Json{{"name", "Iris"}}})},
        {"meshes",
         plana::core::Json::MakeArray({plana::core::Json{{"primitives", plana::core::Json::MakeArray({Primitive})}}})},
        {"buffers", plana::core::Json::MakeArray({Buffer})},
        {"bufferViews",
         {{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", PositionBytes}},
          {{"buffer", 0}, {"byteOffset", PositionBytes}, {"byteLength", IndexBytes}}}},
        {"accessors",
         {{{"bufferView", 0},
           {"componentType", 5126},
           {"count", 8},
           {"type", "VEC3"},
           {"min", {-0.05, 1.38, 0.0}},
           {"max", {0.05, 1.42, 0.0}}},
          {{"bufferView", 1}, {"componentType", 5125}, {"count", 12}, {"type", "SCALAR"}}}},
    };
    std::ofstream(Directory / "eyes.gltf") << plana::core::ToCompactJsonText(Gltf);
    std::ofstream(Directory / "eyes.gltf.cook.json")
        << R"({"materials": [{"match": "Iris", "shading_model": "Toon", "role": "Eye", "eye_parallax": true}]})";
}

template <typename EntryType>
std::vector<EntryType> ReadChunk(const std::vector<plana::u8>& Container, plana::u32 ChunkId) {
    const auto Directory = plana::asset::ParseAssetContainerDirectory(Container);
    REQUIRE(Directory);
    const plana::asset::AssetChunkEntry* const Chunk = plana::asset::FindChunkEntry(Directory->Chunks, ChunkId);
    REQUIRE(Chunk != nullptr);
    std::vector<EntryType> Entries(Chunk->SizeBytes / sizeof(EntryType));
    std::memcpy(Entries.data(), Container.data() + Chunk->OffsetBytes, Chunk->SizeBytes);
    return Entries;
}

}  // namespace

TEST_CASE("Material samples cook the Blender shader ball as one static mesh", "[cooker][asset]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_shader_ball_test");
    const auto Source =
        plana::test::GetContentDirectory().parent_path() / "scripts/content/shader_ball/shader_ball.gltf";
    plana::cooker::GltfCookOptions Options{};
    Options.LogicalPrefix = "engine://models/shader_ball";
    const auto Cook = plana::cooker::CookGltfFile(Source.string(), Temporary.Path.string(), Options);
    if (!Cook) {
        FAIL("Cook error: " << Cook.error().Message);
    }
    CHECK(Cook->MeshesCooked == 1u);
    CHECK(Cook->SkeletonsCooked == 0u);
    CHECK(Cook->AnimationsCooked == 0u);
}
#endif

#if defined(PLANA_HAS_COOKER)
TEST_CASE("A character's coarse levels of detail use its first vertices", "[cooker][skinning]") {
    // A bumpy cloth. The joint of each vertex is its row, so a vertex that lost its bones is found.
    constexpr plana::u32 Side = 33;
    plana::cooker::RawMeshCookInput Cloth{};
    Cloth.VertexFlags = plana::asset::MeshVertexFlags::HasSkinning;
    for (plana::u32 Row = 0; Row < Side; ++Row) {
        for (plana::u32 Column = 0; Column < Side; ++Column) {
            const float Height = 0.1f * static_cast<float>((Row * 7u + Column * 3u) % 5u);
            Cloth.Vertices.push_back({.Position = {static_cast<float>(Column), Height, static_cast<float>(Row)}});
            Cloth.SkinVertices.push_back(
                {.JointIndices = {static_cast<plana::u16>(Row), 0u, 0u, 0u}, .WeightsUnorm16 = {65535u, 0u, 0u, 0u}}
            );
            if (Row + 1u < Side && Column + 1u < Side) {
                const plana::u32 Corner = Row * Side + Column;
                for (const plana::u32 Offset : {0u, Side, 1u, 1u, Side, Side + 1u}) {
                    Cloth.Indices.push_back(Corner + Offset);
                }
            }
        }
    }
    Cloth.Submeshes = {{.IndexCount = static_cast<plana::u32>(Cloth.Indices.size())}};
    Cloth.MaterialSlotPaths = {""};
    const auto Cooked = plana::cooker::CookMeshData(Cloth, plana::core::Uuid{});
    REQUIRE(Cooked);

    const auto Indices = ReadChunk<plana::u32>(Cooked->ContainerBytes, plana::asset::ChunkIndexU32);
    const plana::asset::SubmeshBinaryDescription& Submesh = Cooked->Submeshes.at(0);
    REQUIRE(Submesh.LodCount > 1u);
    const auto VerticesOf = [&](plana::u32 Lod) {
        const auto Used = std::span(Indices).subspan(Submesh.Lods[Lod].FirstIndex, Submesh.Lods[Lod].IndexCount);
        return std::set<plana::u32>(Used.begin(), Used.end());
    };
    CHECK(VerticesOf(0).size() == plana::usize{Side} * Side);
    CHECK(*VerticesOf(0).rbegin() == Side * Side - 1u);
    const std::set<plana::u32> Coarsest = VerticesOf(Submesh.LodCount - 1u);
    CHECK(Coarsest.size() < VerticesOf(0).size());
    CHECK(*Coarsest.rbegin() == Coarsest.size() - 1u);

    const auto Vertices =
        ReadChunk<plana::asset::PbrStaticVertex>(Cooked->ContainerBytes, plana::asset::ChunkVertexBase);
    const auto Bones =
        ReadChunk<plana::asset::SkinnedVertexBinary>(Cooked->ContainerBytes, plana::asset::ChunkVertexSkin);
    REQUIRE(Vertices.size() == Bones.size());
    plana::usize Misplaced = 0;
    for (plana::usize Index = 0; Index < Vertices.size(); ++Index) {
        Misplaced += Vertices[Index].Position[2] != static_cast<float>(Bones[Index].JointIndices[0]) ? 1u : 0u;
    }
    CHECK(Misplaced == 0u);
}
#endif

TEST_CASE("Cooker reads the glTF IOR, specular and clearcoat material extensions", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_material_extensions_test");
    WriteMaterialExtensionsGltf(Temporary.Path);

    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = false;
    Options.GenerateMipmaps = false;
    Options.LogicalPrefix = "engine://models/coat";
    const plana::core::Result<plana::cooker::GltfCookSummary> Cook = plana::cooker::CookGltfFile(
        (Temporary.Path / "coat.gltf").string(),
        (Temporary.Path / "cooked").string(),
        Options
    );
    if (!Cook) {
        FAIL("Cook error: " << Cook.error().Message);
    }

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const plana::asset::MaterialLease CoatedHandle = Assets.LoadMaterialSync("engine://models/coat/mat_0");
    const auto Coated = Assets.GetMaterial(CoatedHandle.Get());
    REQUIRE(Coated != nullptr);
    CHECK(Coated->Description.Ior == 1.33f);
    CHECK(Coated->Description.SpecularFactor == 0.5f);
    CHECK(Coated->Description.SpecularColorFactor == std::array<float, 3>{1.0f, 0.5f, 0.25f});
    CHECK(Coated->Description.ClearcoatFactor == 0.8f);
    CHECK(Coated->Description.ClearcoatRoughnessFactor == 0.1f);

    const plana::asset::MaterialLease PlainHandle = Assets.LoadMaterialSync("engine://models/coat/mat_1");
    const auto Plain = Assets.GetMaterial(PlainHandle.Get());
    REQUIRE(Plain != nullptr);
    const plana::asset::MaterialBinaryDescription Defaults{};
    CHECK(Plain->Description.Ior == Defaults.Ior);
    CHECK(Plain->Description.SpecularFactor == Defaults.SpecularFactor);
    CHECK(Plain->Description.ClearcoatFactor == Defaults.ClearcoatFactor);

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#endif
}

TEST_CASE("Cooker measures where each vertex lies on its iris", "[cooker][asset][toon]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_iris_test");
    WriteTwoEyesGltf(Temporary.Path);

    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = false;
    Options.LogicalPrefix = "engine://models/eyes";
    const plana::core::Result<plana::cooker::GltfCookSummary> Cook = plana::cooker::CookGltfFile(
        (Temporary.Path / "eyes.gltf").string(),
        (Temporary.Path / "cooked").string(),
        Options
    );
    if (!Cook) {
        FAIL("Cook error: " << Cook.error().Message);
    }

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    {
        const plana::asset::MeshLease Lease = Assets.LoadMeshSync("engine://models/eyes/mesh_0");
        const plana::asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get());
        REQUIRE(Mesh != nullptr);
        REQUIRE(Mesh->HasExtraAttributes());
        REQUIRE(Mesh->Vertices.size() == 8u);
        for (plana::usize Vertex = 0; Vertex < Mesh->Vertices.size(); ++Vertex) {
            const auto& Position = Mesh->Vertices[Vertex].Position;
            const float MiddleX = Position[0] > 0.0f ? 0.04f : -0.04f;
            CHECK(Mesh->ExtraVertices[Vertex].Uv1[0] == Catch::Approx((Position[0] - MiddleX) / 0.01f).margin(1e-3));
            CHECK(Mesh->ExtraVertices[Vertex].Uv1[1] == Catch::Approx((Position[1] - 1.4f) / 0.02f).margin(1e-3));
        }
    }

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#endif
}

TEST_CASE("Cooker keeps the brightness of an HDR panorama", "[cooker][asset][sky]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_hdr_cooker_test");
    const std::filesystem::path Source = Temporary.Path / "sky.hdr";
    {
        // Radiance RGBE: a mantissa byte / 256 * 2^(exponent byte - 128), so every pixel is (8, 4, 2).
        std::ofstream File(Source, std::ios::binary);
        File << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 4\n";
        for (plana::u32 Pixel = 0; Pixel < 8u; ++Pixel) {
            File << "\x80\x40\x20\x84";
        }
    }
    const std::filesystem::path CookedDirectory = Temporary.Path / "cooked";
    const plana::core::Result<plana::cooker::ImageCookSummary> Cooked =
        plana::cooker::CookImageFile(Source.string(), CookedDirectory.string(), "engine://sky/test", true, false);
    if (!Cooked) {
        FAIL(Cooked.error().Message);
    }

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const plana::asset::TextureLease Texture = Assets.LoadTextureSync("engine://sky/test");
    const plana::asset::TextureAssetPtr Loaded = Assets.GetTexture(Texture.Get());
    REQUIRE(Loaded != nullptr);
    CHECK(Loaded->Header.PixelFormat == plana::asset::CookedPixelFormat::RGBA16Float);
    CHECK(Loaded->Header.MipLevels == 3u);
    REQUIRE(Loaded->Mips.front().Pixels.size() == 64u);  // 4 x 2 pixels of four halves
    std::array<plana::u16, 4> Halves{};
    std::memcpy(Halves.data(), Loaded->Mips.front().Pixels.data(), sizeof(Halves));
    CHECK(Halves == std::array<plana::u16, 4>{0x4800, 0x4400, 0x4000, 0x3C00});
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Cooker turns one image into a texture under its logical key", "[cooker][asset][particles]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_image_cooker_test");
    const std::filesystem::path Source =
        plana::test::GetContentDirectory() / "particles" / "textures" / "sparkle_star.png";
    REQUIRE(std::filesystem::exists(Source));
    CHECK(plana::cooker::IsImageSourceExtension(".PNG"));
    CHECK_FALSE(plana::cooker::IsImageSourceExtension(".gltf"));

    const std::filesystem::path CookedDirectory = Temporary.Path / "cooked";
    const plana::core::Result<plana::cooker::ImageCookSummary> Cooked = plana::cooker::CookImageFile(
        Source.string(),
        CookedDirectory.string(),
        "engine://particles/textures/sparkle_star.png",
        true,
        false
    );
    if (!Cooked) {
        FAIL(Cooked.error().Message);
    }
    CHECK(Cooked->Width == 64u);
    CHECK(Cooked->Height == 64u);
    const plana::core::Result<plana::cooker::ImageCookSummary> Again =
        plana::cooker::CookImageFile(Source.string(), CookedDirectory.string(), "", true, false);
    REQUIRE(Again);
    CHECK(Again->LogicalKey == "engine://textures/sparkle_star.png");
    CHECK(Again->SkippedUpToDate);
    const plana::core::Result<plana::cooker::ImageCookSummary> NoRoot =
        plana::cooker::CookImageFile(Source.string(), CookedDirectory.string(), "textures/sparkle_star", true, false);
    REQUIRE_FALSE(NoRoot);
    CHECK(NoRoot.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK(NoRoot.error().Message.find("content root") != std::string::npos);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const plana::asset::TextureLease Texture = Assets.LoadTextureSync("engine://particles/textures/sparkle_star.png");
    REQUIRE(Assets.GetState(Texture.Get()) == plana::asset::AssetLoadState::Ready);
    const plana::asset::TextureAssetPtr Loaded = Assets.GetTexture(Texture.Get());
    REQUIRE(Loaded != nullptr);
    CHECK(Loaded->Header.Width == 64u);
    CHECK(Loaded->Header.MipLevels > 1u);
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("A game's cooked images load from its own content/cooked next to the engine's", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_game_image_cooker_test");
    const std::filesystem::path Textures = plana::test::GetContentDirectory() / "particles" / "textures";
    const std::filesystem::path EngineRoot = Temporary.Path / "engine";
    const std::filesystem::path GameRoot = Temporary.Path / "game";
    REQUIRE(
        plana::cooker::CookImageFile(
            (Textures / "leaf.png").string(),
            (EngineRoot / "cooked").string(),
            "engine://particles/textures/leaf.png",
            false,
            false
        )
    );
    REQUIRE(
        plana::cooker::CookImageFile(
            (Textures / "sparkle_star.png").string(),
            (GameRoot / "cooked").string(),
            "game://ui/star",
            false,
            false
        )
    );

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = EngineRoot.string();
    VfsConfig.GameContentRoot = GameRoot.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    REQUIRE(Assets.ReloadManifest("game://cooked/asset_manifest.json"));

    CHECK(Assets.ResolveCookedPath("game://ui/star").starts_with("game://cooked/"));
    CHECK(Assets.ResolveCookedPath("engine://particles/textures/leaf.png").starts_with("cooked/"));
    for (const std::string_view Key : {"game://ui/star", "engine://particles/textures/leaf.png"}) {
        const plana::asset::TextureLease Texture = Assets.LoadTextureSync(Key);
        CHECK(Assets.GetTexture(Texture.Get()) != nullptr);
    }
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Files that differ only in their extension cook side by side, each with its own sidecar", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    const plana::test::ScopedTemporaryDirectory Temporary("plana_same_name_test");
    const std::filesystem::path Content = plana::test::GetContentDirectory();
    std::filesystem::copy_file(Content / "particles/textures/leaf.png", Temporary.Path / "hero.png");
    std::filesystem::copy_file(Content / "models/ual_mannequin/ual_mannequin.glb", Temporary.Path / "hero.glb");
    std::ofstream(Temporary.Path / "hero.png.cook.json") << R"({"unrelated_channels": true})";

    const std::string Cooked = (Temporary.Path / "cooked").string();
    REQUIRE(
        plana::cooker::CookImageFile(
            (Temporary.Path / "hero.png").string(),
            Cooked,
            "engine://hero.png",
            true,
            false,
            false
        )
    );
    // A model refuses the image's sidecar, so this fails if it reads that file.
    REQUIRE(
        plana::cooker::CookGltfFile(
            (Temporary.Path / "hero.glb").string(),
            Cooked,
            {.GenerateLods = false, .GenerateMipmaps = false, .LogicalPrefix = "engine://hero.glb"}
        )
    );
    const plana::core::Json Manifest = plana::test::ReadJsonFile(Temporary.Path / "cooked" / "asset_manifest.json");
    CHECK(Manifest["assets"]["engine://hero.png"]["kind"] == "Texture");
    CHECK(Manifest["assets"]["engine://hero.glb"]["kind"] == "Mesh");
    CHECK(Manifest["models"].Contains("engine://hero.glb"));
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("A compressed cook keeps an image of unrelated channels uncompressed and linear", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_unrelated_channels_test");
    const std::filesystem::path Source = Temporary.Path / "noise.png";
    std::filesystem::copy_file(
        plana::test::GetContentDirectory() / "particles" / "textures" / "sparkle_star.png",
        Source
    );
    const std::filesystem::path Sidecar = Temporary.Path / "noise.png.cook.json";
    const auto Cook = [&] {
        return plana::cooker::CookImageFile(
            Source.string(),
            (Temporary.Path / "cooked").string(),
            "engine://noise",
            true,
            false,
            true
        );
    };
    std::ofstream(Sidecar) << R"({"unrelated_channel": true})";
    const plana::core::Result<plana::cooker::ImageCookSummary> Misspelled = Cook();
    REQUIRE_FALSE(Misspelled);
    CHECK(Misspelled.error().Message.contains("unrelated_channel"));
    CHECK(Misspelled.error().Message.contains("noise.png.cook.json"));

    std::filesystem::rename(Sidecar, Temporary.Path / "noise.cook.json");
    const plana::core::Result<plana::cooker::ImageCookSummary> Misnamed = Cook();
    REQUIRE_FALSE(Misnamed);
    CHECK(Misnamed.error().Message.contains("noise.cook.json"));
    std::filesystem::remove(Temporary.Path / "noise.cook.json");

    std::ofstream(Sidecar) << R"({"unrelated_channels": true})";
    REQUIRE(Cook());
    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize(plana::platform::VfsConfig{.CustomContentRoot = Temporary.Path.string()});
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const plana::asset::TextureLease Texture = Assets.LoadTextureSync("engine://noise");
    const plana::asset::TextureAssetPtr Loaded = Assets.GetTexture(Texture.Get());
    REQUIRE(Loaded != nullptr);
    CHECK(Loaded->Header.PixelFormat == plana::asset::CookedPixelFormat::RGBA8Unorm);
    CHECK(Loaded->Header.IsSrgb == 0u);
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Compressed cooks store color as BC7 and normal maps as BC5; HDR stays half float", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_block_cooker_test");
    const std::filesystem::path Source =
        plana::test::GetContentDirectory() / "particles" / "textures" / "sparkle_star.png";
    const plana::core::Result<plana::cooker::ImageCookSummary> Cooked = plana::cooker::CookImageFile(
        Source.string(),
        (Temporary.Path / "cooked").string(),
        "engine://particles/textures/sparkle_star.png",
        true,
        false,
        true
    );
    if (!Cooked) {
        FAIL(Cooked.error().Message);
    }
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const plana::asset::TextureLease Texture = Assets.LoadTextureSync("engine://particles/textures/sparkle_star.png");
    REQUIRE(Assets.GetState(Texture.Get()) == plana::asset::AssetLoadState::Ready);
    const plana::asset::TextureAssetPtr Loaded = Assets.GetTexture(Texture.Get());
    REQUIRE(Loaded != nullptr);
    CHECK(Loaded->Header.PixelFormat == plana::asset::CookedPixelFormat::BC7Srgb);
    CHECK(Loaded->Header.MipLevels == 7u);
    REQUIRE(Loaded->Mips.size() == 7u);
    CHECK(Loaded->Mips.front().Pixels.size() == plana::usize{16} * 16u * 16u);
    CHECK(Loaded->Mips.back().Pixels.size() == 16u);
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();

    plana::cooker::DecodedImageRgba Flat{};
    Flat.Width = 8;
    Flat.Height = 8;
    for (plana::u32 Texel = 0; Texel < 64u; ++Texel) {
        Flat.PixelsRgba8.insert(Flat.PixelsRgba8.end(), {128u, 128u, 255u, 255u});
    }
    const plana::core::Result<plana::cooker::CookedTexture> Normal = plana::cooker::CookDecodedTexture(
        Flat,
        plana::cooker::TextureSemantic::NormalMapLinear,
        plana::core::Uuid::FromName("flat_normal"),
        false,
        true
    );
    REQUIRE(Normal);
    CHECK(Normal->Header.PixelFormat == plana::asset::CookedPixelFormat::BC5Unorm);
    CHECK(Normal->Header.IsNormalMap == 1u);

    plana::cooker::DecodedImageRgba Hdr{};
    Hdr.Width = 4;
    Hdr.Height = 4;
    Hdr.IsHdrFloat = true;
    Hdr.PixelsRgba32F.assign(64, 2.0f);
    const plana::core::Result<plana::cooker::CookedTexture> HdrCooked = plana::cooker::CookDecodedTexture(
        Hdr,
        plana::cooker::TextureSemantic::HdrEnvironment,
        plana::core::Uuid::FromName("hdr"),
        false,
        true
    );
    REQUIRE(HdrCooked);
    CHECK(HdrCooked->Header.PixelFormat == plana::asset::CookedPixelFormat::RGBA16Float);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Cooker reads an IES profile and folds its symmetry", "[cooker][render]") {
#if defined(PLANA_HAS_COOKER)
    const std::string Text =
        "IESNA:LM-63-2002\r\n[TEST] quadrant\r\nTILT=INCLUDE\r\n1\r\n2\r\n0 90\r\n1 1\r\n"
        "1 -1 2 3 2 1 2 0 0 0\r\n1 1 100\r\n0 45 90\r\n0 90\r\n100 50 0\r\n200 100 0\r\n";
    const plana::core::Result<plana::cooker::IesProfile> Profile = plana::cooker::ParseIesProfile(Text);
    if (!Profile) {
        FAIL(Profile.error().Message);
    }
    CHECK(Profile->VerticalAnglesDeg.size() == 3u);
    CHECK(Profile->HorizontalAnglesDeg.size() == 2u);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 0.0f, 0.0f) == 200.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 0.0f, 90.0f) == 400.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 0.0f, 45.0f) == 300.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 22.5f, 0.0f) == 150.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 67.5f, 90.0f) == 100.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 0.0f, 180.0f) == 200.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 0.0f, 270.0f) == 400.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 0.0f, 135.0f) == 300.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 0.0f, -90.0f) == 400.0f);

    const std::string HalfCircle =
        "IESNA:LM-63-2002\r\nTILT=NONE\r\n"
        "1 -1 1 2 3 1 2 0 0 0\r\n1 1 100\r\n0 90\r\n90 180 270\r\n100 0\r\n200 0\r\n300 0\r\n";
    const plana::core::Result<plana::cooker::IesProfile> Half = plana::cooker::ParseIesProfile(HalfCircle);
    REQUIRE(Half);
    CHECK(plana::cooker::SampleIesProfile(*Half, 0.0f, 90.0f) == 100.0f);
    CHECK(plana::cooker::SampleIesProfile(*Half, 0.0f, 135.0f) == 150.0f);
    CHECK(plana::cooker::SampleIesProfile(*Half, 0.0f, 0.0f) == 200.0f);
    CHECK(plana::cooker::SampleIesProfile(*Half, 0.0f, 45.0f) == 150.0f);
    CHECK(plana::cooker::SampleIesProfile(*Half, 0.0f, 315.0f) == 250.0f);
    CHECK(plana::cooker::SampleIesProfile(*Profile, 120.0f, 0.0f) == 0.0f);

    const plana::cooker::DecodedImageRgba Image = plana::cooker::BakeIesProfileImage(*Profile);
    REQUIRE(Image.IsHdrFloat);
    REQUIRE(Image.Width == 128u);
    REQUIRE(Image.Height == 64u);
    REQUIRE(Image.PixelsRgba32F.size() == std::size_t{128u} * 64u * 4u);
    const auto Texel = [&Image](plana::u32 Column, plana::u32 Row) {
        return Image.PixelsRgba32F[(static_cast<std::size_t>(Row) * Image.Width + Column) * 4u];
    };
    CHECK(Texel(0, 16) > 0.95f);
    CHECK(Texel(0, 16) <= 1.0f);
    CHECK(Texel(0, 0) > 0.49f);
    CHECK(Texel(0, 0) < 0.53f);
    CHECK(Texel(127, 16) == 0.0f);
    CHECK(Image.PixelsRgba32F[3] == 1.0f);

    const plana::core::Result<plana::cooker::IesProfile> Bilateral =
        plana::cooker::ParseIesProfile("TILT=NONE\n1 -1 1 2 3 1 2 0 0 0\n1 1 100\n0 90\n0 90 180\n10 0\n20 0\n30 0\n");
    REQUIRE(Bilateral);
    CHECK(plana::cooker::SampleIesProfile(*Bilateral, 0.0f, 270.0f) == 20.0f);
    CHECK(plana::cooker::SampleIesProfile(*Bilateral, 0.0f, 225.0f) == 25.0f);
    const plana::core::Result<plana::cooker::IesProfile> Round =
        plana::cooker::ParseIesProfile("TILT=NONE\n1 -1 1 2 1 1 2 0 0 0\n1 1 100\n0 90\n0\n8 2\n");
    REQUIRE(Round);
    CHECK(plana::cooker::SampleIesProfile(*Round, 45.0f, 123.0f) == 5.0f);
    CHECK(plana::cooker::BakeIesProfileImage(*Round).Height == 1u);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Cooker refuses IES profiles it cannot read", "[cooker][render]") {
#if defined(PLANA_HAS_COOKER)
    const auto Refusal = [](const std::string& Text) {
        const plana::core::Result<plana::cooker::IesProfile> Profile = plana::cooker::ParseIesProfile(Text);
        REQUIRE_FALSE(Profile);
        CHECK(Profile.error().Code == plana::core::ErrorCode::InvalidData);
        return Profile.error().Message;
    };
    const std::string Header = "TILT=NONE\n1 -1 1 2 1 ";
    CHECK(Refusal("IESNA:LM-63-2002\n1 2 3\n").find("TILT") != std::string::npos);
    CHECK(Refusal("TILT=NONE").find("nothing after") != std::string::npos);
    CHECK(Refusal("TILT=lamp.tlt\n").find("separate tilt file") != std::string::npos);
    CHECK(Refusal("TILT=INCLUDE\n1\n3\n0 10\n").find("TILT=INCLUDE") != std::string::npos);
    CHECK(Refusal("TILT=NONE\n1 -1 1 2\n").find("header numbers") != std::string::npos);
    CHECK(Refusal(Header + "2 2 0 0 0\n1 1 100\n0 90\n0\n1 0\n").find("type 2") != std::string::npos);
    CHECK(Refusal("TILT=NONE\n1 -1 1 1 1 1 2 0 0 0\n1 1 100\n0\n0\n1\n").find("at least 2") != std::string::npos);
    CHECK(Refusal(Header + "1 2 0 0 0\n1 1 100\n0 90\n0\n1\n").find("cut short") != std::string::npos);
    CHECK(Refusal(Header + "1 2 0 0 0\n1 1 100\n90 0\n0\n1 0\n").find("ascending") != std::string::npos);
    CHECK(Refusal(Header + "1 2 0 0 0\n1 1 100\n0 90\n0\n0 0\n").find("zero") != std::string::npos);
    CHECK(Refusal(Header + "1 2 0 0 0\n1 1 100\n0 90\n0\n1 x\n").find("cut short") != std::string::npos);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Cooker turns an IES file into a linear lookup texture without mips", "[cooker][asset][render]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_ies_cooker_test");
    const std::filesystem::path Source = plana::test::GetContentDirectory() / "lights" / "ies" / "downlight.ies";
    REQUIRE(std::filesystem::exists(Source));
    CHECK(plana::cooker::IsImageSourceExtension(".IES"));
    const plana::core::Result<plana::cooker::ImageCookSummary> Cooked = plana::cooker::CookImageFile(
        Source.string(),
        (Temporary.Path / "cooked").string(),
        "engine://lights/ies/downlight.ies",
        true,
        false
    );
    if (!Cooked) {
        FAIL(Cooked.error().Message);
    }
    CHECK(Cooked->Width == 128u);
    CHECK(Cooked->Height == 1u);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const plana::asset::TextureLease Texture = Assets.LoadTextureSync("engine://lights/ies/downlight.ies");
    REQUIRE(Assets.GetState(Texture.Get()) == plana::asset::AssetLoadState::Ready);
    const plana::asset::TextureAssetPtr Loaded = Assets.GetTexture(Texture.Get());
    REQUIRE(Loaded != nullptr);
    CHECK(Loaded->Header.PixelFormat == plana::asset::CookedPixelFormat::RGBA16Float);
    CHECK(Loaded->Header.MipLevels == 1u);
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();

    const std::filesystem::path Broken = Temporary.Path / "broken.ies";
    {
        std::ofstream Out(Broken, std::ios::binary);
        Out << "IESNA:LM-63-2002\nno tilt line\n";
    }
    const plana::core::Result<plana::cooker::ImageCookSummary> Refused =
        plana::cooker::CookImageFile(Broken.string(), (Temporary.Path / "cooked").string(), "", true, false);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("broken.ies") != std::string::npos);
    CHECK(Refused.error().Message.find("TILT") != std::string::npos);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Cooker keeps every joint of a skin with more than 1024 joints", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    // MMD models with many physics bones have over 1024 skin joints; a cap there dropped the extra joints and left
    // their vertices bound to the wrong ones. A 1200-joint chain with one triangle bound to the last joint.
    plana::test::ScopedTemporaryDirectory Temporary("plana_big_skeleton_test");
    constexpr plana::u32 JointCount = 1200u;
    WriteJointSkinGltf(Temporary.Path, JointCount, true);

    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = false;
    Options.GenerateMipmaps = false;
    Options.LogicalPrefix = "engine://models/big";
    const plana::core::Result<plana::cooker::GltfCookSummary> Cook = plana::cooker::CookGltfFile(
        (Temporary.Path / "big.gltf").string(),
        (Temporary.Path / "cooked").string(),
        Options
    );
    if (!Cook) {
        FAIL("Cook error: " << Cook.error().Message);
    }
    REQUIRE(Cook->SkeletonsCooked == 1u);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const plana::asset::SkeletonLease SkeletonHandle = Assets.LoadSkeletonSync("engine://models/big/skeleton");
    const auto Skeleton = Assets.GetSkeleton(SkeletonHandle.Get());
    REQUIRE(Skeleton != nullptr);
    CHECK(Skeleton->Joints.size() == JointCount);
    const plana::asset::MeshLease MeshHandle = Assets.LoadMeshSync("engine://models/big/mesh_0");
    const auto Mesh = Assets.GetMesh(MeshHandle.Get());
    REQUIRE(Mesh != nullptr);
    REQUIRE(Mesh->HasSkinning());
    for (const plana::asset::SkinnedVertexBinary& Skin : Mesh->SkinVertices) {
        CHECK(Skin.JointIndices[0] == JointCount - 1u);
    }

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#endif
}

TEST_CASE("Cooker puts parents first when a skin lists a child before its parent", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_child_first_skin_test");
    WriteJointSkinGltf(Temporary.Path, 3u, true, true);
    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = false;
    Options.GenerateMipmaps = false;
    Options.LogicalPrefix = "engine://models/child_first";
    REQUIRE(
        plana::cooker::CookGltfFile(
            (Temporary.Path / "big.gltf").string(),
            (Temporary.Path / "cooked").string(),
            Options
        )
    );

    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize(plana::platform::VfsConfig{.CustomContentRoot = Temporary.Path.string()});
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const plana::asset::SkeletonLease SkeletonLease = Assets.LoadSkeletonSync("engine://models/child_first/skeleton");
    const auto Skeleton = Assets.GetSkeleton(SkeletonLease.Get());
    REQUIRE(Skeleton != nullptr);
    REQUIRE(Skeleton->Joints.size() == 3u);
    for (plana::usize Index = 0; Index < 3u; ++Index) {
        CHECK(Skeleton->Joints[Index].Name == "Joint" + std::to_string(Index));
        CHECK(Skeleton->Joints[Index].ParentIndex == static_cast<plana::i32>(Index) - 1);
    }
    // The vertices name the skin's last joint, which is the root here.
    const plana::asset::MeshLease MeshLease = Assets.LoadMeshSync("engine://models/child_first/mesh_0");
    const auto Mesh = Assets.GetMesh(MeshLease.Get());
    REQUIRE(Mesh != nullptr);
    REQUIRE(Mesh->HasSkinning());
    CHECK(Mesh->SkinVertices.front().JointIndices[0] == 0u);

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#endif
}

TEST_CASE("Cooker refuses a skeleton over the joint limit instead of dropping joints", "[cooker][asset]") {
#if defined(PLANA_HAS_COOKER)
    // Silently cutting the skeleton at the limit once left an MMD model's jacket bound to the wrong joints.
    plana::test::ScopedTemporaryDirectory Temporary("plana_too_big_skeleton_test");
    const plana::u32 JointCount = static_cast<plana::u32>(plana::asset::MaxSkeletonJoints) + 1u;
    WriteJointSkinGltf(Temporary.Path, JointCount, false);

    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = false;
    Options.GenerateMipmaps = false;
    Options.LogicalPrefix = "engine://models/big";
    const plana::core::Result<plana::cooker::GltfCookSummary> Cook = plana::cooker::CookGltfFile(
        (Temporary.Path / "big.gltf").string(),
        (Temporary.Path / "cooked").string(),
        Options
    );
    REQUIRE_FALSE(Cook);
    CHECK(Cook.error().Code == plana::core::ErrorCode::Unsupported);
    CHECK(Cook.error().Message.find(std::to_string(JointCount) + " joints") != std::string::npos);
#endif
}
