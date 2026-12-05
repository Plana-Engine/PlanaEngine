#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/TextureCooker.h"
#endif

namespace {

std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE("Cooked pixel sizes: block-compressed and undefined formats have no per-pixel size", "[asset]") {
    using plana::asset::CookedPixelFormat;
    CHECK(plana::asset::GetCookedBytesPerPixel(CookedPixelFormat::RGBA8Srgb) == 4u);
    CHECK(plana::asset::GetCookedBytesPerPixel(CookedPixelFormat::RGBA16Float) == 8u);
    CHECK(plana::asset::GetCookedBytesPerPixel(CookedPixelFormat::RGBA32Float) == 16u);
    CHECK(plana::asset::GetCookedBytesPerPixel(CookedPixelFormat::BC7Srgb) == 0u);
    CHECK(plana::asset::GetCookedBytesPerPixel(CookedPixelFormat::Undefined) == 0u);
}

TEST_CASE("Humanoid helpers: upper-body bones and expression preset names", "[asset][humanoid]") {
    using plana::asset::ExpressionPresetId;
    using plana::asset::HumanoidBoneId;
    CHECK(plana::asset::IsUpperBodyHumanoidBone(HumanoidBoneId::RightLittleDistal));
    CHECK_FALSE(plana::asset::IsUpperBodyHumanoidBone(HumanoidBoneId::LeftUpperLeg));
    CHECK(std::string_view{plana::asset::ExpressionPresetIdToString(ExpressionPresetId::LookRight)} == "lookRight");
    CHECK(std::string_view{plana::asset::ExpressionPresetIdToString(ExpressionPresetId::Invalid)} == "invalid");
    CHECK(std::string_view{plana::asset::ExpressionPresetIdToString(ExpressionPresetId::Count)} == "invalid");
    CHECK(plana::asset::ParseExpressionPresetId("lookRight") == ExpressionPresetId::LookRight);
}

TEST_CASE("Material rule fields share one vocabulary between cook.json and material.patch", "[asset]") {
    using plana::asset::MaterialBinaryDescription;
    MaterialBinaryDescription Description{};
    std::string Error;

    REQUIRE(
        plana::asset::ApplyMaterialRuleFields(
            nlohmann::json{
                {"match", "ignored by the rule fields"},
                {"shading_model", "toon"},
                {"role", "hair"},
                {"outline", false},
                {"eye_parallax", true},
                {"custom_params", {0.1, 0.9}},
                {"toon_params", {0.5}},
                {"shade_color", {0.2, 0.3, 0.4}},
            },
            Description,
            Error
        )
    );
    CHECK(Description.ShadingModel == plana::asset::ShadingModelId::Toon);
    CHECK(Description.PartRole == plana::asset::MaterialPartRole::Hair);
    CHECK((Description.ToonFlags & plana::asset::MaterialToonFlags::DisableOutline) != 0u);
    CHECK((Description.ToonFlags & plana::asset::MaterialToonFlags::EyeParallax) != 0u);
    CHECK((Description.ToonFlags & plana::asset::MaterialToonFlags::HasShadeColor) != 0u);
    CHECK(Description.CustomParams == std::array<plana::f32, 4>{0.1f, 0.9f, 0.0f, 0.0f});
    CHECK(Description.ToonParams == std::array<plana::f32, 4>{0.5f, 1.0f, 1.0f, 1.0f});

    // Describe -> apply reproduces the same values.
    const nlohmann::json Described = plana::asset::DescribeMaterialRuleFields(Description);
    CHECK(Described["role"] == "Hair");
    CHECK(Described["shading_model"] == "Toon");
    MaterialBinaryDescription Copy{};
    REQUIRE(plana::asset::ApplyMaterialRuleFields(Described, Copy, Error));
    CHECK(plana::asset::DescribeMaterialRuleFields(Copy) == Described);

    // A malformed value fails and leaves the desc untouched.
    const plana::asset::MaterialPartRole RoleBefore = Description.PartRole;
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(nlohmann::json{{"role", "Cloth"}, {"outline", 1}}, Description, Error)
    );
    CHECK_FALSE(Error.empty());
    CHECK(Description.PartRole == RoleBefore);
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(
            nlohmann::json{{"toon_params", nlohmann::json::array()}},
            Description,
            Error
        )
    );
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(nlohmann::json{{"shading_model", "Hologram"}}, Description, Error)
    );

    CHECK(plana::asset::IsMaterialRuleField("toon_params"));
    CHECK_FALSE(plana::asset::IsMaterialRuleField("face_sdf"));
    CHECK_FALSE(plana::asset::IsMaterialRuleField("match"));
}

TEST_CASE("Material header chunks from older, shorter layouts still decode", "[asset]") {
    using plana::asset::MaterialBinaryDescription;
    using plana::asset::MaterialBinaryDescriptionMinBytes;

    MaterialBinaryDescription Cooked{};
    Cooked.BaseColorFactor = {0.25f, 0.5f, 0.75f, 1.0f};
    Cooked.ShadingModel = plana::asset::ShadingModelId::Toon;
    Cooked.PartRole = plana::asset::MaterialPartRole::Hair;
    Cooked.MatCapTextureHash = {0x1234u, 0x5678u};
    std::vector<plana::u8> Bytes(sizeof(MaterialBinaryDescription));
    std::memcpy(Bytes.data(), &Cooked, sizeof(MaterialBinaryDescription));

    SECTION("the current layout round-trips") {
        MaterialBinaryDescription Decoded{};
        REQUIRE(plana::asset::DecodeMaterialBinaryDescription(Bytes, Decoded));
        CHECK(Decoded.BaseColorFactor == Cooked.BaseColorFactor);
        CHECK(Decoded.ShadingModel == Cooked.ShadingModel);
        CHECK(Decoded.MatCapTextureHash == Cooked.MatCapTextureHash);
    }

    SECTION("the first cooked layout decodes with later fields at their defaults") {
        MaterialBinaryDescription Decoded{};
        Decoded.BaseColorFactor = {9.0f, 9.0f, 9.0f, 9.0f};
        REQUIRE(
            plana::asset::DecodeMaterialBinaryDescription(
                std::span<const plana::u8>(Bytes.data(), MaterialBinaryDescriptionMinBytes),
                Decoded
            )
        );
        CHECK(Decoded.BaseColorFactor == Cooked.BaseColorFactor);
        CHECK(Decoded.ShadingModel == plana::asset::ShadingModelId::Toon);
        CHECK(Decoded.PartRole == plana::asset::MaterialPartRole::Hair);
        // MatCapTextureHash is the last field of the first layout.
        CHECK(Decoded.MatCapTextureHash == Cooked.MatCapTextureHash);
        // When fields are appended, check here that they decode to their defaults from this short chunk.
    }

    SECTION("too short or larger than this build's layout is rejected") {
        MaterialBinaryDescription Decoded{};
        CHECK_FALSE(
            plana::asset::DecodeMaterialBinaryDescription(
                std::span<const plana::u8>(Bytes.data(), MaterialBinaryDescriptionMinBytes - 8u),
                Decoded
            )
        );
        Bytes.resize(sizeof(MaterialBinaryDescription) + 8u, 0u);
        CHECK_FALSE(plana::asset::DecodeMaterialBinaryDescription(Bytes, Decoded));
    }
}

TEST_CASE("Asset binary format preserves M4/M8 extension headers and Content-Addressed round-trip", "[asset][m3]") {
    using namespace plana::asset;

    STATIC_REQUIRE(sizeof(AssetContainerHeader) == 64);
    STATIC_REQUIRE(sizeof(AssetChunkEntry) == 32);
    STATIC_REQUIRE(sizeof(PbrStaticVertex) == 48);
    STATIC_REQUIRE(sizeof(ExtraMeshVertex) == 16);
    STATIC_REQUIRE(sizeof(SkeletonHeaderBinaryDescription) == 16);
    STATIC_REQUIRE(sizeof(AudioHeaderBinaryDescription) == 32);
    REQUIRE(static_cast<plana::u8>(CookedPixelFormat::BC7Unorm) >= 10u);

    const std::vector<plana::u8> ChunkA = {10, 20, 30, 40, 50};
    const std::vector<plana::u8> ChunkB = {99, 88, 77};
    const plana::core::Uuid SourceHash = plana::core::Uuid::FromName("unit-test-source");

    const std::array<AssetChunkWriteInput, 2> Inputs = {{
        {.ChunkId = ChunkMeshHeader, .Flags = 1u, .Payload = ChunkA},
        {.ChunkId = ChunkIndexU32, .Flags = 2u, .Payload = ChunkB},
    }};

    std::vector<plana::u8> Encoded;
    plana::core::Uuid ContentHash{};
    REQUIRE(SerializeAssetContainer(AssetKind::Mesh, SourceHash, Inputs, Encoded, &ContentHash));
    REQUIRE(ContentHash.IsValid());
    REQUIRE(Encoded.size() >= sizeof(AssetContainerHeader) + 2 * sizeof(AssetChunkEntry));

    AssetContainerHeader DecodedHeader{};
    std::vector<AssetChunkEntry> DecodedChunks;
    REQUIRE(ParseAssetContainerDirectory(Encoded, DecodedHeader, DecodedChunks));
    REQUIRE(DecodedHeader.Kind == AssetKind::Mesh);
    REQUIRE(DecodedChunks.size() == 2);

    const AssetChunkEntry* FoundA = FindChunkEntry(DecodedChunks, ChunkMeshHeader);
    REQUIRE(FoundA != nullptr);
    REQUIRE(FoundA->SizeBytes == ChunkA.size());
    REQUIRE(Encoded[static_cast<plana::usize>(FoundA->OffsetBytes) + 2u] == 30u);
}

TEST_CASE(
    "VFS ReadRange and AssetManager ReadChunkAsync stream cooked glTF 2.0 assets cleanly",
    "[asset][cooker][m3]"
) {
    plana::test::ScopedTemporaryDirectory Temporary("plana_m3_cooker_test");
    const std::filesystem::path SourceGltf = GetContentDirectory() / "models" / "pbr_test_kit" / "pbr_test_kit.gltf";
    REQUIRE(std::filesystem::exists(SourceGltf));

#if defined(PLANA_HAS_COOKER)
    const std::filesystem::path CookedDirectory = Temporary.Path / "cooked";
    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = true;
    Options.GenerateMipmaps = true;
    Options.LogicalPrefix = "engine://models/test_kit";

    const plana::cooker::GltfCookSummary FirstCook =
        plana::cooker::CookGltfFile(SourceGltf.string(), CookedDirectory.string(), Options);
    INFO("Cook error: " << FirstCook.ErrorMessage);
    REQUIRE(FirstCook.Success);
    REQUIRE(FirstCook.MeshesCooked == 2);
    REQUIRE(FirstCook.MaterialsCooked == 2);
    REQUIRE(FirstCook.TexturesCooked >= 3);

    // Second incremental cook must skip up-to-date Content-Addressed artifacts!
    const plana::cooker::GltfCookSummary SecondCook =
        plana::cooker::CookGltfFile(SourceGltf.string(), CookedDirectory.string(), Options);
    REQUIRE(SecondCook.Success);
    REQUIRE(SecondCook.SkippedUpToDateCount >= 5);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    REQUIRE(Vfs.Initialize(VfsConfig));

    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);

    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const plana::asset::CookedModelEntry* Prefab = Assets.FindModelPrefab("engine://models/test_kit");
    REQUIRE(Prefab != nullptr);
    REQUIRE(Prefab->Nodes.size() == 2);

    // Verify ReadChunkAsync reads exact magic header bytes ("PAST") asynchronously
    const std::string ResolvedMeshFile = Assets.ResolveCookedPath("engine://models/test_kit/mesh_1");
    REQUIRE(!ResolvedMeshFile.empty());

    auto AsyncDone = std::make_shared<std::atomic<bool>>(false);
    auto ReadMagic = std::make_shared<plana::u32>(0u);
    const plana::core::JobHandle ChunkJob = Assets.ReadChunkAsync(
        ResolvedMeshFile,
        0,
        sizeof(plana::asset::AssetContainerHeader),
        [AsyncDone, ReadMagic](plana::asset::ChunkReadResult&& Result) {
            if (Result.Success && Result.Bytes.size() >= sizeof(plana::u32)) {
                std::memcpy(ReadMagic.get(), Result.Bytes.data(), sizeof(plana::u32));
            }
            AsyncDone->store(true, std::memory_order_release);
        }
    );
    Jobs.Wait(ChunkJob);
    REQUIRE(AsyncDone->load(std::memory_order_acquire));
    REQUIRE(*ReadMagic == plana::asset::AssetContainerMagic);

    // Request mesh, material, and texture asynchronously and verify COLOR_0 + TEXCOORD_1 preserved
    const auto MeshHandle = Assets.RequestMeshAsync("engine://models/test_kit/mesh_1");
    const auto MaterialHandle = Assets.RequestMaterialAsync("engine://models/test_kit/mat_0");
    const auto TextureHandle = Assets.RequestTextureAsync("engine://models/test_kit/tex_0_albedo");
    REQUIRE(MeshHandle.IsValid());
    REQUIRE(MaterialHandle.IsValid());
    REQUIRE(TextureHandle.IsValid());

    Assets.WaitAllPending();
    REQUIRE(Assets.GetMeshState(MeshHandle) == plana::asset::AssetLoadState::Ready);
    REQUIRE(Assets.GetMaterialState(MaterialHandle) == plana::asset::AssetLoadState::Ready);
    REQUIRE(Assets.GetTextureState(TextureHandle) == plana::asset::AssetLoadState::Ready);

    const auto LoadedMesh = Assets.GetMesh(MeshHandle);
    REQUIRE(LoadedMesh != nullptr);
    REQUIRE(!LoadedMesh->Vertices.empty());
    REQUIRE(LoadedMesh->HasExtraAttributes());
    REQUIRE((LoadedMesh->Header.VertexFlags & plana::asset::MeshVertexFlags::HasColor0) != 0u);
    REQUIRE((LoadedMesh->Header.VertexFlags & plana::asset::MeshVertexFlags::HasTextureCoordinate1) != 0u);
    REQUIRE(LoadedMesh->Submeshes.front().LodCount >= 2u);

    // Calling LoadMeshSync from inside a ReadChunkAsync completion callback must not self-deadlock
    auto CallbackLoaded = std::make_shared<std::atomic<bool>>(false);
    const plana::core::JobHandle NestedChunkJob = Assets.ReadChunkAsync(
        ResolvedMeshFile,
        0,
        sizeof(plana::asset::AssetContainerHeader),
        [&Assets, CallbackLoaded](plana::asset::ChunkReadResult&& Result) {
            if (Result.Success) {
                const auto SyncHandle = Assets.LoadMeshSync("engine://models/test_kit/mesh_0");
                if (SyncHandle.IsValid() && Assets.GetMesh(SyncHandle) != nullptr) {
                    CallbackLoaded->store(true, std::memory_order_release);
                }
                Assets.ReleaseMesh(SyncHandle);
            }
        }
    );
    Jobs.Wait(NestedChunkJob);
    REQUIRE(CallbackLoaded->load(std::memory_order_acquire));

    // Reference-counted release & eviction
    Assets.ReleaseMesh(MeshHandle);
    Assets.ReleaseMaterial(MaterialHandle);
    Assets.ReleaseTexture(TextureHandle);
    REQUIRE(Assets.CollectUnreferenced() == 4u);

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#endif
}

#if defined(PLANA_HAS_COOKER)
namespace {

// Writes Directory/big.gltf: a JointCount-joint skin with one triangle bound to the last joint. Chained joints nest
// each under the previous one; otherwise every joint hangs off joint 0 (keeps huge skeletons shallow for Debug stacks).
void WriteJointSkinGltf(const std::filesystem::path& Directory, plana::u32 JointCount, bool Chained) {
    const auto LastJoint = static_cast<plana::u16>(JointCount - 1u);
    std::vector<plana::u8> Bin;
    const auto Append = [&Bin](const void* Data, std::size_t Size) {
        const auto* Bytes = static_cast<const plana::u8*>(Data);
        Bin.insert(Bin.end(), Bytes, Bytes + Size);
    };
    const std::array<float, 9> Positions{0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    Append(Positions.data(), sizeof(Positions));
    for (int V = 0; V < 3; ++V) {
        const std::array<plana::u16, 4> Joints{LastJoint, 0u, 0u, 0u};
        Append(Joints.data(), sizeof(Joints));
    }
    for (int V = 0; V < 3; ++V) {
        const std::array<float, 4> Weights{1.0f, 0.0f, 0.0f, 0.0f};
        Append(Weights.data(), sizeof(Weights));
    }
    const std::array<plana::u16, 4> Indices{0u, 1u, 2u, 0u};
    Append(Indices.data(), sizeof(Indices));
    {
        std::ofstream Out(Directory / "big.bin", std::ios::binary);
        Out.write(reinterpret_cast<const char*>(Bin.data()), static_cast<std::streamsize>(Bin.size()));
    }

    nlohmann::json Nodes = nlohmann::json::array();
    nlohmann::json SkinJoints = nlohmann::json::array();
    for (plana::u32 J = 0; J < JointCount; ++J) {
        nlohmann::json Node{{"name", "Joint" + std::to_string(J)}, {"translation", {0.0, 0.01, 0.0}}};
        if (Chained && J + 1u < JointCount) {
            Node["children"] = {J + 1u};
        } else if (!Chained && J == 0u) {
            nlohmann::json Children = nlohmann::json::array();
            for (plana::u32 Child = 1u; Child < JointCount; ++Child) {
                Children.push_back(Child);
            }
            Node["children"] = Children;
        }
        Nodes.push_back(Node);
        SkinJoints.push_back(J);
    }
    Nodes.push_back({{"name", "Body"}, {"mesh", 0}, {"skin", 0}});
    nlohmann::json Scene{{"nodes", {0, JointCount}}};
    const nlohmann::json Gltf{
        {"asset", {{"version", "2.0"}}},
        {"scene", 0},
        {"scenes", {Scene}},
        {"nodes", Nodes},
        {"skins", {{{"joints", SkinJoints}}}},
        {"meshes",
         {{{"primitives", {{{"attributes", {{"POSITION", 0}, {"JOINTS_0", 1}, {"WEIGHTS_0", 2}}}, {"indices", 3}}}}}}},
        {"buffers", {{{"uri", "big.bin"}, {"byteLength", Bin.size()}}}},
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
        Out << Gltf.dump();
    }
}

}  // namespace
#endif

TEST_CASE("Cooker turns one image into a texture under its logical key", "[asset][cooker][particles]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_image_cooker_test");
    const std::filesystem::path Source = GetContentDirectory() / "particles" / "textures" / "sparkle_star.png";
    REQUIRE(std::filesystem::exists(Source));
    CHECK(plana::cooker::IsImageSourceExtension(".PNG"));
    CHECK_FALSE(plana::cooker::IsImageSourceExtension(".gltf"));

    const std::filesystem::path CookedDirectory = Temporary.Path / "cooked";
    const plana::cooker::ImageCookSummary Cooked = plana::cooker::CookImageFile(
        Source.string(),
        CookedDirectory.string(),
        "engine://particles/textures/sparkle_star",
        true,
        false
    );
    INFO(Cooked.ErrorMessage);
    REQUIRE(Cooked.Success);
    CHECK(Cooked.Width == 64u);
    CHECK(Cooked.Height == 64u);
    const plana::cooker::ImageCookSummary Again =
        plana::cooker::CookImageFile(Source.string(), CookedDirectory.string(), "", true, false);
    REQUIRE(Again.Success);
    CHECK(Again.LogicalKey == "engine://textures/sparkle_star");
    CHECK(Again.SkippedUpToDate);
    CHECK_FALSE(
        plana::cooker::CookImageFile(Source.string(), CookedDirectory.string(), "textures/sparkle_star", true, false)
            .Success
    );

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    REQUIRE(Vfs.Initialize(VfsConfig));
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const plana::asset::TextureAssetHandle Texture = Assets.LoadTextureSync("engine://particles/textures/sparkle_star");
    REQUIRE(Assets.GetTextureState(Texture) == plana::asset::AssetLoadState::Ready);
    const plana::asset::TextureAssetPtr Loaded = Assets.GetTexture(Texture);
    REQUIRE(Loaded != nullptr);
    CHECK(Loaded->Header.Width == 64u);
    CHECK(Loaded->Header.MipLevels > 1u);
    Assets.ReleaseTexture(Texture);
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Cooker keeps every joint of a skin with more than 1024 joints", "[asset][cooker]") {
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
    const plana::cooker::GltfCookSummary Cook = plana::cooker::CookGltfFile(
        (Temporary.Path / "big.gltf").string(),
        (Temporary.Path / "cooked").string(),
        Options
    );
    INFO("Cook error: " << Cook.ErrorMessage);
    REQUIRE(Cook.Success);
    REQUIRE(Cook.SkeletonsCooked == 1u);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    REQUIRE(Vfs.Initialize(VfsConfig));
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const auto SkeletonHandle = Assets.LoadSkeletonSync("engine://models/big/skeleton");
    const auto Skeleton = Assets.GetSkeleton(SkeletonHandle);
    REQUIRE(Skeleton != nullptr);
    CHECK(Skeleton->Joints.size() == JointCount);
    const auto MeshHandle = Assets.LoadMeshSync("engine://models/big/mesh_0");
    const auto Mesh = Assets.GetMesh(MeshHandle);
    REQUIRE(Mesh != nullptr);
    REQUIRE(Mesh->HasSkinning());
    for (const plana::asset::SkinnedVertexBinary& Skin : Mesh->SkinVertices) {
        CHECK(Skin.JointIndices[0] == JointCount - 1u);
    }

    Assets.ReleaseSkeleton(SkeletonHandle);
    Assets.ReleaseMesh(MeshHandle);
    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#endif
}

TEST_CASE("Cooker refuses a skeleton over the joint limit instead of dropping joints", "[asset][cooker]") {
#if defined(PLANA_HAS_COOKER)
    // Silently cutting the skeleton at the limit once left an MMD model's jacket bound to the wrong joints.
    plana::test::ScopedTemporaryDirectory Temporary("plana_too_big_skeleton_test");
    const plana::u32 JointCount = static_cast<plana::u32>(plana::asset::MaxSkeletonJoints) + 1u;
    WriteJointSkinGltf(Temporary.Path, JointCount, false);

    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = false;
    Options.GenerateMipmaps = false;
    Options.LogicalPrefix = "engine://models/big";
    const plana::cooker::GltfCookSummary Cook = plana::cooker::CookGltfFile(
        (Temporary.Path / "big.gltf").string(),
        (Temporary.Path / "cooked").string(),
        Options
    );
    CHECK_FALSE(Cook.Success);
    CHECK(Cook.SkeletonsCooked == 0u);
    INFO("Cook error: " << Cook.ErrorMessage);
    CHECK(Cook.ErrorMessage.find(std::to_string(JointCount) + " joints") != std::string::npos);
#endif
}

TEST_CASE("AssetManager rejects corrupted .passet containers and deduplicates alias requests", "[asset][cooker][m3]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_m3_asset_hardening_test");

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.generic_string();
    REQUIRE(Vfs.Initialize(VfsConfig));

    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);

    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    // Assets load by key only; each crafted file gets an engine:// key in the manifest.
    nlohmann::json TestManifest = {
        {"schema_version", plana::asset::AssetManifestSchemaVersion},
        {"assets", nlohmann::json::object()},
    };
    const auto RouteCookedFile = [&](const std::string& Key, const std::string& CookedPath) {
        TestManifest["assets"][Key] = {{"cooked_path", CookedPath}};
        REQUIRE(Vfs.WriteTextAtomic("cooked/asset_manifest.json", TestManifest.dump(2)));
        REQUIRE(Assets.ReloadManifest("cooked/asset_manifest.json"));
    };

    // 1. Craft a malformed Texture .passet with MipLevel = 99 (>= 32 shift UB) -> must fail safely!
    plana::asset::TextureHeaderBinaryDescription BadTextureHdr{};
    BadTextureHdr.Width = 4;
    BadTextureHdr.Height = 4;
    BadTextureHdr.MipLevels = 2;
    BadTextureHdr.ArrayLayers = 1;
    BadTextureHdr.PixelFormat = plana::asset::CookedPixelFormat::RGBA8Unorm;

    const std::array<plana::u8, 64> DummyPixels{};
    const std::array<plana::asset::AssetChunkWriteInput, 2> BadTextureChunks = {{
        {
            .ChunkId = plana::asset::ChunkTextureHeader,
            .Payload =
                std::span<const plana::u8>(reinterpret_cast<const plana::u8*>(&BadTextureHdr), sizeof(BadTextureHdr)),
        },
        {
            .ChunkId = plana::asset::ChunkTextureMip,
            .Param0 = 99u,  // Out-of-bounds mip level
            .Param1 = 4u | (4u << 16u),
            .Payload = DummyPixels,
        },
    }};
    std::vector<plana::u8> BadTextureBytes;
    REQUIRE(
        plana::asset::SerializeAssetContainer(
            plana::asset::AssetKind::Texture,
            plana::core::Uuid::FromName("bad_tex"),
            BadTextureChunks,
            BadTextureBytes
        )
    );
    REQUIRE(Vfs.WriteBytesAtomic("cooked/bad_mip.passet", BadTextureBytes));
    RouteCookedFile("engine://test/bad_mip", "cooked/bad_mip.passet");

    const auto BadTextureHandle = Assets.LoadTextureSync("engine://test/bad_mip");
    REQUIRE(BadTextureHandle.IsValid());
    REQUIRE(Assets.GetTextureState(BadTextureHandle) == plana::asset::AssetLoadState::Failed);
    REQUIRE(Assets.GetTexture(BadTextureHandle) == nullptr);
    Assets.ReleaseTexture(BadTextureHandle);

    // 2. Craft a malformed Mesh .passet with out-of-range submesh index -> must fail safely!
    plana::asset::MeshHeaderBinaryDescription BadMeshHdr{};
    BadMeshHdr.TotalVertexCount = 3;
    BadMeshHdr.TotalIndexCount = 3;
    BadMeshHdr.SubmeshCount = 1;
    std::array<plana::asset::PbrStaticVertex, 3> TriangleVertices{};
    std::array<plana::u32, 3> BadIndices = {0u, 1u, 99u};  // Index 99 >= VertexCount(3)
    plana::asset::SubmeshBinaryDescription BadSub{};
    BadSub.BaseVertex = 0;
    BadSub.VertexCount = 3;
    BadSub.LodCount = 1;
    BadSub.Lods[0] = {.FirstIndex = 0, .IndexCount = 3, .ScreenError = 0.0f};

    const std::array<plana::asset::AssetChunkWriteInput, 4> BadMeshChunks = {{
        {.ChunkId = plana::asset::ChunkMeshHeader,
         .Payload = std::span<const plana::u8>(reinterpret_cast<const plana::u8*>(&BadMeshHdr), sizeof(BadMeshHdr))},
        {.ChunkId = plana::asset::ChunkSubmeshTable,
         .Payload = std::span<const plana::u8>(reinterpret_cast<const plana::u8*>(&BadSub), sizeof(BadSub))},
        {.ChunkId = plana::asset::ChunkVertexBase,
         .Payload = std::span<const plana::u8>(
             reinterpret_cast<const plana::u8*>(TriangleVertices.data()),
             sizeof(TriangleVertices)
         )},
        {.ChunkId = plana::asset::ChunkIndexU32,
         .Payload =
             std::span<const plana::u8>(reinterpret_cast<const plana::u8*>(BadIndices.data()), sizeof(BadIndices))},
    }};
    std::vector<plana::u8> BadMeshBytes;
    REQUIRE(
        plana::asset::SerializeAssetContainer(
            plana::asset::AssetKind::Mesh,
            plana::core::Uuid::FromName("bad_mesh"),
            BadMeshChunks,
            BadMeshBytes
        )
    );
    REQUIRE(Vfs.WriteBytesAtomic("cooked/bad_mesh.passet", BadMeshBytes));
    RouteCookedFile("engine://test/bad_mesh", "cooked/bad_mesh.passet");

    const auto BadMeshHandle = Assets.LoadMeshSync("engine://test/bad_mesh");
    REQUIRE(BadMeshHandle.IsValid());
    REQUIRE(Assets.GetMeshState(BadMeshHandle) == plana::asset::AssetLoadState::Failed);
    Assets.ReleaseMesh(BadMeshHandle);

    // 2b. Craft a truncated/forged .passet claiming 16 GiB TotalFileBytes & chunk SizeBytes on a
    //     tiny physical file -> must reject before allocating OutPayload (no OOM)!
    std::vector<plana::u8> ForgedGiantBytes = BadMeshBytes;
    plana::asset::AssetContainerHeader ForgedHdr{};
    std::memcpy(&ForgedHdr, ForgedGiantBytes.data(), sizeof(ForgedHdr));
    ForgedHdr.TotalFileBytes = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    std::memcpy(ForgedGiantBytes.data(), &ForgedHdr, sizeof(ForgedHdr));
    plana::asset::AssetChunkEntry ForgedChunk{};
    std::memcpy(&ForgedChunk, ForgedGiantBytes.data() + sizeof(ForgedHdr), sizeof(ForgedChunk));
    ForgedChunk.SizeBytes = 8ULL * 1024ULL * 1024ULL * 1024ULL;
    std::memcpy(ForgedGiantBytes.data() + sizeof(ForgedHdr), &ForgedChunk, sizeof(ForgedChunk));
    REQUIRE(Vfs.WriteBytesAtomic("cooked/forged_giant.passet", ForgedGiantBytes));
    RouteCookedFile("engine://test/forged_giant", "cooked/forged_giant.passet");

    const auto ForgedHandle = Assets.LoadMeshSync("engine://test/forged_giant");
    REQUIRE(ForgedHandle.IsValid());
    REQUIRE(Assets.GetMeshState(ForgedHandle) == plana::asset::AssetLoadState::Failed);
    Assets.ReleaseMesh(ForgedHandle);

#if defined(PLANA_HAS_COOKER)
    // 3. Odd NPOT (5x3) mipmap cooking preserves bright right/bottom edge texels + deduplicates
    //    loads only by its engine:// key.
    plana::cooker::DecodedImageRgba OddImage{};
    OddImage.Width = 5;
    OddImage.Height = 3;
    OddImage.PixelsRgba8.assign(5ULL * 3ULL * 4ULL, 0u);
    // Paint only the rightmost column (x == 4) white; old 2x2 floor box filter dropped x == 4!
    for (plana::u32 Y = 0; Y < 3u; ++Y) {
        const plana::usize Off = (static_cast<plana::usize>(Y) * 5u + 4u) * 4u;
        OddImage.PixelsRgba8[Off + 0] = 255u;
        OddImage.PixelsRgba8[Off + 1] = 255u;
        OddImage.PixelsRgba8[Off + 2] = 255u;
        OddImage.PixelsRgba8[Off + 3] = 255u;
    }
    const auto CookedOdd = plana::cooker::CookDecodedTexture(
        OddImage,
        plana::cooker::TextureSemantic::LinearData,
        plana::core::Uuid::FromName("odd_npot"),
        true
    );
    REQUIRE(CookedOdd.Success);
    const std::string CookedRelative = "cooked/" + CookedOdd.ContentHash.ToString() + ".passet";
    REQUIRE(Vfs.WriteBytesAtomic(CookedRelative, CookedOdd.ContainerBytes));

    RouteCookedFile("engine://textures/odd", CookedRelative);

    // One name per asset: the content hash, a bare key and a backslash spelling load nothing.
    const auto H1 = Assets.RequestTextureAsync("engine://textures/odd");
    REQUIRE(H1.IsValid());
    CHECK_FALSE(Assets.RequestTextureAsync(CookedOdd.ContentHash.ToString()).IsValid());
    CHECK_FALSE(Assets.RequestTextureAsync("textures/odd").IsValid());
    CHECK_FALSE(Assets.RequestTextureAsync("engine://textures\\odd").IsValid());
    REQUIRE(Assets.GetTextureRefCount(H1) == 1u);
    Assets.WaitAllPending();

    const auto LoadedOdd = Assets.GetTexture(H1);
    REQUIRE(LoadedOdd != nullptr);
    REQUIRE(LoadedOdd->Mips.size() >= 3u);
    // Final 1x1 mip must retain non-zero contribution from the x == 4 edge column!
    REQUIRE(LoadedOdd->Mips.back().Pixels[0] > 30u);

    Assets.ReleaseTexture(H1);
#endif

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
}

namespace {

// Member-function bundle so one contract check runs against every asset kind of AssetManager.
template <typename HandleType, typename DataType>
struct AssetKindApi {
    const char* Name;
    HandleType (plana::asset::AssetManager::*RegisterMemory)(std::string_view, DataType);
    HandleType (plana::asset::AssetManager::*RequestAsync)(std::string_view);
    HandleType (plana::asset::AssetManager::*LoadSync)(std::string_view);
    void (plana::asset::AssetManager::*Release)(HandleType);
    plana::asset::AssetLoadState (plana::asset::AssetManager::*GetState)(HandleType) const;
    plana::u32 (plana::asset::AssetManager::*GetRefCount)(HandleType) const;
};

template <typename HandleType, typename DataType>
void CheckAssetKindCacheContract(plana::asset::AssetManager& Assets, const AssetKindApi<HandleType, DataType>& Api) {
    using plana::asset::AssetLoadState;
    INFO("asset kind: " << Api.Name);
    const std::string MemoryKey = std::string("engine://memory/") + Api.Name;

    // A registered key is served from the cache and every request takes one reference.
    const HandleType First = (Assets.*Api.RegisterMemory)(MemoryKey, DataType{});
    REQUIRE(First.IsValid());
    CHECK((Assets.*Api.GetState)(First) == AssetLoadState::Ready);
    CHECK((Assets.*Api.GetRefCount)(First) == 1u);
    CHECK((Assets.*Api.RequestAsync)(MemoryKey) == First);
    CHECK((Assets.*Api.GetRefCount)(First) == 2u);

    // Re-registering replaces the data: old handles go stale, the key follows the new handle.
    const HandleType Second = (Assets.*Api.RegisterMemory)(MemoryKey, DataType{});
    REQUIRE(Second.IsValid());
    CHECK_FALSE(Second == First);
    CHECK((Assets.*Api.GetState)(First) == AssetLoadState::Unloaded);
    CHECK((Assets.*Api.GetRefCount)(First) == 0u);
    CHECK((Assets.*Api.GetRefCount)(Second) == 3u);
    CHECK((Assets.*Api.RequestAsync)(MemoryKey) == Second);
    CHECK((Assets.*Api.GetRefCount)(Second) == 4u);

    // Releasing a stale handle is ignored; an unreferenced slot is evicted and its handle dies.
    (Assets.*Api.Release)(First);
    CHECK((Assets.*Api.GetRefCount)(Second) == 4u);
    for (int Ref = 0; Ref < 4; ++Ref) {
        (Assets.*Api.Release)(Second);
    }
    (Assets.*Api.Release)(Second);
    CHECK((Assets.*Api.GetRefCount)(Second) == 0u);
    CHECK(Assets.CollectUnreferenced() == 1u);
    CHECK((Assets.*Api.GetState)(Second) == AssetLoadState::Unloaded);

    // A load that fails stays cached as Failed (no reload storm) until its references are dropped.
    const std::string MissingKey = std::string("engine://missing/") + Api.Name;
    const HandleType Missing = (Assets.*Api.LoadSync)(MissingKey);
    REQUIRE(Missing.IsValid());
    CHECK((Assets.*Api.GetState)(Missing) == AssetLoadState::Failed);
    CHECK((Assets.*Api.RequestAsync)(MissingKey) == Missing);
    CHECK((Assets.*Api.GetRefCount)(Missing) == 2u);
    CHECK(Assets.CollectUnreferenced() == 0u);
    (Assets.*Api.Release)(Missing);
    (Assets.*Api.Release)(Missing);
    CHECK(Assets.CollectUnreferenced() == 1u);
    CHECK((Assets.*Api.GetState)(Missing) == AssetLoadState::Unloaded);
}

}  // namespace

TEST_CASE("AssetManager applies one cache contract to every asset kind", "[asset]") {
    using plana::asset::AssetManager;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary("plana_asset_table_contract_test");
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.generic_string();
    REQUIRE(Vfs.Initialize(VfsConfig));
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::MeshAssetHandle, plana::asset::MeshAssetData>{
            .Name = "mesh",
            .RegisterMemory = &AssetManager::RegisterMemoryMesh,
            .RequestAsync = &AssetManager::RequestMeshAsync,
            .LoadSync = &AssetManager::LoadMeshSync,
            .Release = &AssetManager::ReleaseMesh,
            .GetState = &AssetManager::GetMeshState,
            .GetRefCount = &AssetManager::GetMeshRefCount,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::TextureAssetHandle, plana::asset::TextureAssetData>{
            .Name = "texture",
            .RegisterMemory = &AssetManager::RegisterMemoryTexture,
            .RequestAsync = &AssetManager::RequestTextureAsync,
            .LoadSync = &AssetManager::LoadTextureSync,
            .Release = &AssetManager::ReleaseTexture,
            .GetState = &AssetManager::GetTextureState,
            .GetRefCount = &AssetManager::GetTextureRefCount,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::MaterialAssetHandle, plana::asset::MaterialAssetData>{
            .Name = "material",
            .RegisterMemory = &AssetManager::RegisterMemoryMaterial,
            .RequestAsync = &AssetManager::RequestMaterialAsync,
            .LoadSync = &AssetManager::LoadMaterialSync,
            .Release = &AssetManager::ReleaseMaterial,
            .GetState = &AssetManager::GetMaterialState,
            .GetRefCount = &AssetManager::GetMaterialRefCount,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::SkeletonAssetHandle, plana::asset::SkeletonAssetData>{
            .Name = "skeleton",
            .RegisterMemory = &AssetManager::RegisterMemorySkeleton,
            .RequestAsync = &AssetManager::RequestSkeletonAsync,
            .LoadSync = &AssetManager::LoadSkeletonSync,
            .Release = &AssetManager::ReleaseSkeleton,
            .GetState = &AssetManager::GetSkeletonState,
            .GetRefCount = &AssetManager::GetSkeletonRefCount,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::AnimationAssetHandle, plana::asset::AnimationAssetData>{
            .Name = "animation",
            .RegisterMemory = &AssetManager::RegisterMemoryAnimation,
            .RequestAsync = &AssetManager::RequestAnimationAsync,
            .LoadSync = &AssetManager::LoadAnimationSync,
            .Release = &AssetManager::ReleaseAnimation,
            .GetState = &AssetManager::GetAnimationState,
            .GetRefCount = &AssetManager::GetAnimationRefCount,
        }
    );

    CHECK(Assets.Inspect().at("alive_meshes") == 0);
    CHECK(Assets.Inspect().at("alive_animations") == 0);

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
}
