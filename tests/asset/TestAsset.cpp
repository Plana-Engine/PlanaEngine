#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <concepts>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <latch>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/Assert.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/ScopeExit.h"
#include "plana/platform/FileSystem.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/TextureCooker.h"
#endif

TEST_CASE("Cooked mip sizes: texel formats by texel, block-compressed formats by whole 4x4 blocks", "[asset]") {
    using plana::asset::CookedPixelFormat;
    using plana::asset::GetCookedMipBytes;
    CHECK(GetCookedMipBytes(CookedPixelFormat::RGBA8Srgb, 3, 2) == 24u);
    CHECK(GetCookedMipBytes(CookedPixelFormat::RGBA16Float, 3, 2) == 48u);
    CHECK(GetCookedMipBytes(CookedPixelFormat::RGBA32Float, 3, 2) == 96u);
    CHECK(GetCookedMipBytes(CookedPixelFormat::BC7Srgb, 8, 8) == 64u);
    CHECK(GetCookedMipBytes(CookedPixelFormat::BC5Unorm, 5, 1) == 32u);
    CHECK(GetCookedMipBytes(CookedPixelFormat::BC7Unorm, 1, 1) == 16u);
    CHECK(GetCookedMipBytes(CookedPixelFormat::Undefined, 4, 4) == 0u);
}

TEST_CASE("A 3ds Max Biped skeleton maps to the humanoid by its bone names", "[asset][humanoid]") {
    using plana::asset::HumanoidBoneId;
    const auto AvatarOf = [](std::initializer_list<const char*> JointNames) {
        plana::asset::SkeletonAssetData Skeleton;
        for (const char* Name : JointNames) {
            Skeleton.Joints.push_back({.Name = Name});
        }
        return plana::asset::BuildHeuristicAvatarFromSkeleton(Skeleton);
    };
    const auto JointOf = [](const plana::asset::HumanoidAvatarData& Avatar, HumanoidBoneId Bone) {
        return Avatar.Bones[static_cast<plana::usize>(Bone)].JointName;
    };

    const plana::asset::HumanoidAvatarData Biped = AvatarOf({
        "Bip001",
        "Bip001 Pelvis",
        "Bip001 Spine",
        "Bip001 Spine1",
        "Bip001 Neck",
        "Bip001 Head",
        "Bip001 HeadNub",
        "Bip001 L Thigh",
        "Bip001 L Calf",
        "Bip001 L Foot",
        "Bip001 L Toe0",
        "Bip001 L Toe0Nub",
        "Bip001 R Thigh",
        "Bip001 R Calf",
        "Bip001 R Foot",
        "Bip001 L Clavicle",
        "Bip001 L UpperArm",
        "Bip001 L Forearm",
        "Bip001 L Hand",
        "Bip001 R UpperArm",
        "Bip001 R Forearm",
        "Bip001 R Hand",
        "Bip001 L Finger0",
        "Bip001 L Finger02",
        "Bip001 L Finger0Nub",
        "Bip001 R Finger1",
        "Bip001 R Finger11",
        "Bip001 R Finger42",
    });
    CHECK(Biped.HasRequiredHumanoidBones());
    CHECK(JointOf(Biped, HumanoidBoneId::Hips) == "Bip001 Pelvis");
    CHECK(JointOf(Biped, HumanoidBoneId::Head) == "Bip001 Head");
    CHECK(JointOf(Biped, HumanoidBoneId::LeftShoulder) == "Bip001 L Clavicle");
    CHECK(JointOf(Biped, HumanoidBoneId::LeftToes) == "Bip001 L Toe0");
    CHECK(JointOf(Biped, HumanoidBoneId::RightLowerLeg) == "Bip001 R Calf");
    CHECK(JointOf(Biped, HumanoidBoneId::LeftThumbMetacarpal) == "Bip001 L Finger0");
    CHECK(JointOf(Biped, HumanoidBoneId::LeftThumbDistal) == "Bip001 L Finger02");
    CHECK(JointOf(Biped, HumanoidBoneId::RightIndexProximal) == "Bip001 R Finger1");
    CHECK(JointOf(Biped, HumanoidBoneId::RightIndexIntermediate) == "Bip001 R Finger11");
    CHECK(JointOf(Biped, HumanoidBoneId::RightLittleDistal) == "Bip001 R Finger42");

    CHECK(JointOf(AvatarOf({"Bip01_L_UpperArm"}), HumanoidBoneId::LeftUpperArm) == "Bip01_L_UpperArm");
    CHECK(JointOf(AvatarOf({"finger1-1.L"}), HumanoidBoneId::LeftIndexIntermediate).empty());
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

TEST_CASE("Material rule fields share one vocabulary between cook.json and material_patch", "[asset]") {
    using plana::asset::MaterialBinaryDescription;
    plana::core::Result<MaterialBinaryDescription> Applied = plana::asset::ApplyMaterialRuleFields(
        plana::core::Json{
            {"match", "ignored by the rule fields"},
            {"shading_model", "toon"},
            {"role", "hair"},
            {"outline", false},
            {"eye_parallax", true},
            {"painted_eye_highlights", true},
            {"custom_params", {0.1, 0.9}},
            {"outline_width_scale", 0.5},
            {"shade_color", {0.2, 0.3, 0.4}},
            {"skin_under_fabric", {0.8, 0.5, 0.4, 0.6}},
            {"ior", 1.33},
            {"specular_color", {1.0, 0.5}},
            {"clearcoat", {0.8, 0.1}},
            {"detail_uv_scale", 16.0},
            {"base_color", {0.5, 0.25, 1.0}},
            {"roughness", 0.3},
            {"alpha_mode", "mask"},
            {"double_sided", true},
        },
        MaterialBinaryDescription{}
    );
    if (!Applied) {
        FAIL(Applied.error().Message);
    }
    const MaterialBinaryDescription Description = *Applied;
    CHECK(Description.Ior == 1.33f);
    CHECK(Description.SpecularColorFactor == std::array<plana::f32, 3>{1.0f, 0.5f, 1.0f});
    CHECK(Description.ClearcoatFactor == 0.8f);
    CHECK(Description.ClearcoatRoughnessFactor == 0.1f);
    CHECK(Description.DetailUvScale == 16.0f);
    CHECK(Description.BaseColorFactor == std::array<plana::f32, 4>{0.5f, 0.25f, 1.0f, 1.0f});
    CHECK(Description.RoughnessFactor == 0.3f);
    CHECK(Description.AlphaMode == plana::asset::MaterialAlphaMode::Mask);
    CHECK(Description.DoubleSided == 1u);
    CHECK(Description.ShadingModel == plana::asset::ShadingModelId::Toon);
    CHECK(Description.PartRole == plana::asset::MaterialPartRole::Hair);
    CHECK((Description.ToonFlags & plana::asset::MaterialToonFlags::DisableOutline) != 0u);
    CHECK((Description.ToonFlags & plana::asset::MaterialToonFlags::EyeParallax) != 0u);
    CHECK((Description.ToonFlags & plana::asset::MaterialToonFlags::PaintedEyeHighlights) != 0u);
    CHECK((Description.ToonFlags & plana::asset::MaterialToonFlags::HasShadeColor) != 0u);
    CHECK(Description.SkinUnderFabric == std::array<plana::f32, 4>{0.8f, 0.5f, 0.4f, 0.6f});
    CHECK(Description.CustomParams == std::array<plana::f32, 4>{0.1f, 0.9f, 0.0f, 0.0f});
    CHECK(Description.ToonParams == std::array<plana::f32, 4>{0.5f, 1.0f, 1.0f, 1.0f});

    const plana::core::Json Described = plana::asset::DescribeMaterialRuleFields(Description);
    CHECK(Described["role"] == "Hair");
    CHECK(Described["shading_model"] == "Toon");
    CHECK(Described["alpha_mode"] == "Mask");
    CHECK(Described["base_color"] == plana::core::Json{0.5, 0.25, 1.0, 1.0});
    plana::core::Result<MaterialBinaryDescription> Copy =
        plana::asset::ApplyMaterialRuleFields(Described, MaterialBinaryDescription{});
    REQUIRE(Copy.has_value());
    CHECK(plana::asset::DescribeMaterialRuleFields(*Copy) == Described);

    const plana::core::Result<MaterialBinaryDescription> BadOutline =
        plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"role", "Cloth"}, {"outline", 1}}, Description);
    REQUIRE_FALSE(BadOutline.has_value());
    CHECK(BadOutline.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK(BadOutline.error().Message.find("outline") != std::string::npos);
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(
            plana::core::Json{{"custom_params", plana::core::Json::MakeArray()}},
            Description
        )
            .has_value()
    );
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"shading_model", "Hologram"}}, Description).has_value()
    );
    CHECK_FALSE(plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"ior", 0.5}}, Description).has_value());
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"detail_uv_scale", 0.0}}, Description).has_value()
    );

    const plana::core::Result<MaterialBinaryDescription> Relief = plana::asset::ApplyMaterialRuleFields(
        plana::core::Json{{"relief_depth_m", 0.012}},
        MaterialBinaryDescription{}
    );
    REQUIRE(Relief.has_value());
    CHECK(Relief->ReliefDepthM == 0.012f);
    CHECK(plana::asset::DescribeMaterialRuleFields(*Relief).Contains("relief_depth_m"));
    // The alpha of the albedo cannot be coverage and height at once, also when a later rule changes only the other
    // field.
    for (const plana::core::Json& Rule : {
             plana::core::Json{{"alpha_mode", "Mask"}},
             plana::core::Json{{"alpha_mode", "Blend"}},
             plana::core::Json{{"shading_model", "Toon"}},
             plana::core::Json{{"relief_depth_m", -0.01}},
         }) {
        CHECK_FALSE(plana::asset::ApplyMaterialRuleFields(Rule, *Relief).has_value());
    }

    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"base_color", {1.0, 0.5}}}, Description).has_value()
    );
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"alpha_mode", "Translucent"}}, Description).has_value()
    );
    const plana::core::Result<MaterialBinaryDescription> TooRough =
        plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"roughness", 5.0}}, Description);
    REQUIRE_FALSE(TooRough.has_value());
    CHECK(TooRough.error().Message.find("roughness") != std::string::npos);
    CHECK_FALSE(
        plana::asset::ApplyMaterialRuleFields(plana::core::Json{{"specular_factor", -0.1}}, Description).has_value()
    );
    CHECK(plana::asset::IsMaterialRuleField("outline_width_scale"));
    CHECK(plana::asset::IsMaterialRuleField("metallic"));
    CHECK_FALSE(plana::asset::IsMaterialRuleField("face_sdf"));
    CHECK_FALSE(plana::asset::IsMaterialRuleField("detail_normal"));
    CHECK_FALSE(plana::asset::IsMaterialRuleField("match"));
}

TEST_CASE("Material header chunks from older, shorter layouts still decode", "[asset]") {
    using plana::asset::MaterialBinaryDescription;
    using plana::asset::MaterialBinaryDescriptionFirstLayoutBytes;

    MaterialBinaryDescription Cooked{};
    Cooked.BaseColorFactor = {0.25f, 0.5f, 0.75f, 1.0f};
    Cooked.ShadingModel = plana::asset::ShadingModelId::Toon;
    Cooked.PartRole = plana::asset::MaterialPartRole::Hair;
    Cooked.MatCapTextureHash = {0x1234u, 0x5678u};
    Cooked.ToonControlTextureHash = {0x9ABCu, 0xDEF0u};
    Cooked.Ior = 1.33f;
    Cooked.ClearcoatFactor = 0.8f;
    std::vector<plana::u8> Bytes(sizeof(MaterialBinaryDescription));
    std::memcpy(Bytes.data(), &Cooked, sizeof(MaterialBinaryDescription));

    SECTION("the current layout round-trips") {
        MaterialBinaryDescription Decoded{};
        REQUIRE(plana::asset::DecodeMaterialBinaryDescription(Bytes, Decoded));
        CHECK(Decoded.BaseColorFactor == Cooked.BaseColorFactor);
        CHECK(Decoded.ShadingModel == Cooked.ShadingModel);
        CHECK(Decoded.MatCapTextureHash == Cooked.MatCapTextureHash);
        CHECK(Decoded.ToonControlTextureHash == Cooked.ToonControlTextureHash);
        CHECK(Decoded.Ior == Cooked.Ior);
        CHECK(Decoded.ClearcoatFactor == Cooked.ClearcoatFactor);
    }

    SECTION("the first cooked layout decodes with later fields at their defaults") {
        MaterialBinaryDescription Decoded{};
        Decoded.BaseColorFactor = {9.0f, 9.0f, 9.0f, 9.0f};
        REQUIRE(
            plana::asset::DecodeMaterialBinaryDescription(
                std::span<const plana::u8>(Bytes.data(), MaterialBinaryDescriptionFirstLayoutBytes),
                Decoded
            )
        );
        CHECK(Decoded.BaseColorFactor == Cooked.BaseColorFactor);
        CHECK(Decoded.ShadingModel == plana::asset::ShadingModelId::Toon);
        CHECK(Decoded.PartRole == plana::asset::MaterialPartRole::Hair);
        CHECK(Decoded.MatCapTextureHash == Cooked.MatCapTextureHash);
        const MaterialBinaryDescription Defaults{};
        CHECK(Decoded.Ior == Defaults.Ior);
        CHECK(Decoded.SpecularFactor == Defaults.SpecularFactor);
        CHECK(Decoded.SpecularColorFactor == Defaults.SpecularColorFactor);
        CHECK(Decoded.ClearcoatFactor == Defaults.ClearcoatFactor);
        CHECK(Decoded.ClearcoatRoughnessFactor == Defaults.ClearcoatRoughnessFactor);
        CHECK(Decoded.DetailNormalTextureHash == Defaults.DetailNormalTextureHash);
        CHECK(Decoded.DetailUvScale == Defaults.DetailUvScale);
        CHECK(Decoded.ToonControlTextureHash == Defaults.ToonControlTextureHash);
    }

    SECTION("too short or larger than this build's layout is rejected") {
        MaterialBinaryDescription Decoded{};
        CHECK_FALSE(
            plana::asset::DecodeMaterialBinaryDescription(
                std::span<const plana::u8>(Bytes.data(), MaterialBinaryDescriptionFirstLayoutBytes - 8u),
                Decoded
            )
        );
        Bytes.resize(sizeof(MaterialBinaryDescription) + 8u, 0u);
        CHECK_FALSE(plana::asset::DecodeMaterialBinaryDescription(Bytes, Decoded));
    }
}

TEST_CASE("Asset binary format preserves extension headers and Content-Addressed round-trip", "[asset]") {
    using namespace plana::asset;

    STATIC_REQUIRE(sizeof(AssetContainerHeader) == 64);
    STATIC_REQUIRE(sizeof(AssetChunkEntry) == 32);
    STATIC_REQUIRE(sizeof(PbrStaticVertex) == 48);
    STATIC_REQUIRE(sizeof(ExtraMeshVertex) == 16);
    STATIC_REQUIRE(sizeof(SkeletonHeaderBinaryDescription) == 16);
    STATIC_REQUIRE(sizeof(AudioHeaderBinaryDescription) == 24);
    REQUIRE(static_cast<plana::u8>(CookedPixelFormat::BC7Unorm) >= 10u);

    const std::vector<plana::u8> ChunkA = {10, 20, 30, 40, 50};
    const std::vector<plana::u8> ChunkB = {99, 88, 77};
    const plana::core::Uuid SourceHash = plana::core::Uuid::FromName("unit-test-source");

    const std::array<AssetChunkWriteInput, 2> Inputs = {{
        {.ChunkId = ChunkMeshHeader, .Flags = 1u, .Payload = ChunkA},
        {.ChunkId = ChunkIndexU32, .Flags = 2u, .Payload = ChunkB},
    }};

    const plana::core::Result<SerializedAssetContainer> Serialized =
        SerializeAssetContainer(AssetKind::Mesh, SourceHash, Inputs);
    REQUIRE(Serialized.has_value());
    const std::vector<plana::u8>& Encoded = Serialized->Bytes;
    REQUIRE(Serialized->ContentHash.IsValid());
    REQUIRE(Encoded.size() >= sizeof(AssetContainerHeader) + 2 * sizeof(AssetChunkEntry));

    const plana::core::Result<AssetContainerDirectory> Decoded = ParseAssetContainerDirectory(Encoded);
    REQUIRE(Decoded.has_value());
    REQUIRE(Decoded->Header.Kind == AssetKind::Mesh);
    REQUIRE(Decoded->Header.ContentHashHigh == Serialized->ContentHash.High);
    const std::vector<AssetChunkEntry>& DecodedChunks = Decoded->Chunks;
    REQUIRE(DecodedChunks.size() == 2);

    const AssetChunkEntry* FoundA = FindChunkEntry(DecodedChunks, ChunkMeshHeader);
    REQUIRE(FoundA != nullptr);
    REQUIRE(FoundA->SizeBytes == ChunkA.size());
    REQUIRE(Encoded[static_cast<plana::usize>(FoundA->OffsetBytes) + 2u] == 30u);
}

TEST_CASE("Asset containers say why they cannot be written or read", "[asset]") {
    using namespace plana::asset;
    const std::array<plana::u8, 4> Payload{1u, 2u, 3u, 4u};
    const AssetChunkWriteInput Chunk{.ChunkId = ChunkMeshHeader, .Payload = Payload};

    CHECK(
        plana::test::FailureMessage(SerializeAssetContainer(AssetKind::Unknown, {}, std::span(&Chunk, 1u))) ==
        "an asset container needs a kind"
    );
    const std::vector<AssetChunkWriteInput> TooMany(MaxAssetContainerChunks + 1u, Chunk);
    CHECK(
        plana::test::FailureMessage(SerializeAssetContainer(AssetKind::Mesh, {}, TooMany)) ==
        "4097 chunks; a container holds at most 4096"
    );

    const plana::core::Result<SerializedAssetContainer> Valid =
        SerializeAssetContainer(AssetKind::Mesh, {}, std::span(&Chunk, 1u));
    REQUIRE(Valid.has_value());
    const auto ReadChanged = [&Valid](auto Change, plana::usize KeepBytes = ~plana::usize{0}) {
        std::vector<plana::u8> Bytes = Valid->Bytes;
        AssetContainerHeader Header = plana::core::ReadPod<AssetContainerHeader>(Bytes).value();
        AssetChunkEntry Entry = plana::core::ReadPod<AssetChunkEntry>(Bytes, sizeof(Header)).value();
        Change(Header, Entry);
        plana::core::WriteBytes(Bytes, 0u, plana::core::BytesOf(Header));
        plana::core::WriteBytes(Bytes, sizeof(Header), plana::core::BytesOf(Entry));
        Bytes.resize(std::min(KeepBytes, Bytes.size()));
        return plana::test::FailureMessage(ParseAssetContainerDirectory(Bytes));
    };
    const auto Unchanged = [](AssetContainerHeader&, AssetChunkEntry&) {};

    CHECK(ReadChanged(Unchanged, 10u) == "shorter than a container header");
    CHECK(ReadChanged(Unchanged, sizeof(AssetContainerHeader) + 8u) == "the chunk table is cut off");
    CHECK(ReadChanged([](AssetContainerHeader& Header, AssetChunkEntry&) {
              Header.Magic = 0u;
          }) == "not an asset container (wrong magic)");
    CHECK(ReadChanged([](AssetContainerHeader& Header, AssetChunkEntry&) {
              Header.SchemaVersion = AssetSchemaVersion + 1u;
          }).ends_with("cook it again"));
    CHECK(ReadChanged([](AssetContainerHeader& Header, AssetChunkEntry&) {
              Header.Kind = AssetKind::Unknown;
          }) == "kind 'Unknown' with 1 chunks");
    CHECK(ReadChanged([](AssetContainerHeader& Header, AssetChunkEntry&) {
              Header.ChunkCount = 5000u;
          }) == "kind 'Mesh' with 5000 chunks");
    CHECK(ReadChanged([](AssetContainerHeader&, AssetChunkEntry& Entry) {
              Entry.SizeBytes = 1u << 20u;
          }) == "chunk 'MSHD' lies past the end of the container");
}

namespace {

// The warnings of the Asset log category while it lives; job threads log too, hence the lock.
class AssetWarnings final {
public:
    AssetWarnings() {
        SinkId = plana::core::Logger::AddSink([this](const plana::core::LogRecord& Record) {
            if (Record.Category == plana::core::LogCategory::Asset && Record.Level == plana::core::LogLevel::Warn) {
                const std::scoped_lock Lock(Mutex);
                Lines.emplace_back(Record.Message);
            }
        });
    }
    ~AssetWarnings() {
        plana::core::Logger::RemoveSink(SinkId);
    }
    AssetWarnings(const AssetWarnings&) = delete;
    AssetWarnings& operator=(const AssetWarnings&) = delete;

    [[nodiscard]] bool Logged(std::string_view Key, std::string_view Reason) {
        const std::scoped_lock Lock(Mutex);
        return std::ranges::any_of(Lines, [&](const std::string& Line) {
            return Line.find(Key) != std::string::npos && Line.find(Reason) != std::string::npos;
        });
    }

private:
    std::mutex Mutex;
    std::vector<std::string> Lines;
    plana::u64 SinkId = 0;
};

}  // namespace

namespace {

class CookedFiles {
public:
    CookedFiles() {
        Vfs.Initialize(plana::platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Vfs, Jobs));
    }
    CookedFiles(const CookedFiles&) = delete;
    CookedFiles& operator=(const CookedFiles&) = delete;
    ~CookedFiles() {
        Assets.Shutdown();
        Jobs.Shutdown();
        Vfs.Shutdown();
    }

    std::string AddToManifest(const std::string& Name) {
        Manifest["assets"]["engine://test/" + Name] = {{"cooked_path", CookedPath(Name)}};
        REQUIRE(Vfs.WriteTextAtomic("cooked/asset_manifest.json", plana::core::ToCanonicalJsonText(Manifest)));
        REQUIRE(Assets.ReloadManifest("cooked/asset_manifest.json"));
        return "engine://test/" + Name;
    }
    std::string WriteBytes(const std::string& Name, std::span<const plana::u8> Bytes) {
        REQUIRE(Vfs.WriteBytesAtomic(CookedPath(Name), Bytes));
        return AddToManifest(Name);
    }
    std::string Write(
        const std::string& Name,
        plana::asset::AssetKind Kind,
        std::span<const plana::asset::AssetChunkWriteInput> Chunks
    ) {
        const plana::core::Result<plana::asset::SerializedAssetContainer> Container =
            plana::asset::SerializeAssetContainer(Kind, plana::core::Uuid::FromName(Name), Chunks);
        REQUIRE(Container.has_value());
        return WriteBytes(Name, Container->Bytes);
    }

    plana::asset::AssetManager Assets;

private:
    [[nodiscard]] static std::string CookedPath(const std::string& Name) {
        return "cooked/" + Name + ".passet";
    }

    plana::test::ScopedTemporaryDirectory Temporary{"plana_asset_load_errors_test"};
    plana::platform::VirtualFileSystem Vfs;
    plana::core::JobSystem Jobs;
    plana::core::Json Manifest = {
        {"schema_version", plana::asset::AssetManifestSchemaVersion},
        {"assets", plana::core::Json::MakeObject()},
    };
};

}  // namespace

TEST_CASE("A cooked file that is missing, cut off or of another kind logs why", "[asset]") {
    using namespace plana::asset;
    using plana::core::BytesOf;
    CookedFiles Files;
    AssetManager& Assets = Files.Assets;
    AssetWarnings Warnings;
    const std::string Missing = Files.AddToManifest("missing");
    const MeshLease MissingLease = Assets.LoadMeshSync(Missing);
    CHECK_FALSE(Assets.GetMesh(MissingLease.Get()));
    CHECK(Warnings.Logged(Missing, "no such cooked file"));

    const std::array<plana::u8, 30> Short{};
    const std::string Truncated = Files.WriteBytes("truncated", Short);
    const MeshLease TruncatedLease = Assets.LoadMeshSync(Truncated);
    CHECK_FALSE(Assets.GetMesh(TruncatedLease.Get()));
    CHECK(Warnings.Logged(Truncated, "shorter than a container header"));

    const SkeletonHeaderBinaryDescription SkeletonHdr{.JointCount = 1u};
    const std::array<AssetChunkWriteInput, 1> SkeletonChunks = {{
        {.ChunkId = ChunkSkeletonHeader, .Payload = BytesOf(SkeletonHdr)},
    }};
    const std::string WrongKind = Files.Write("wrong_kind", AssetKind::Skeleton, SkeletonChunks);
    const MeshLease WrongKindLease = Assets.LoadMeshSync(WrongKind);
    CHECK_FALSE(Assets.GetMesh(WrongKindLease.Get()));
    CHECK(Warnings.Logged(WrongKind, "a 'Skeleton' container"));
}

TEST_CASE("A broken cooked mesh logs why it does not load", "[asset]") {
    using namespace plana::asset;
    using plana::core::BytesOf;
    using plana::core::BytesOfArray;
    CookedFiles Files;
    AssetManager& Assets = Files.Assets;
    AssetWarnings Warnings;
    MeshHeaderBinaryDescription MeshHdr{};
    MeshHdr.TotalVertexCount = 3u;
    MeshHdr.TotalIndexCount = 3u;
    MeshHdr.SubmeshCount = 1u;
    SubmeshBinaryDescription Submesh{};
    Submesh.VertexCount = 3u;
    Submesh.Lods[0] = {.FirstIndex = 0u, .IndexCount = 3u, .SimplifyErrorRelative = 0.0f};
    const std::vector<PbrStaticVertex> Vertices(3u);
    const std::vector<plana::u32> Indices = {0u, 1u, 2u};
    const auto WriteMesh = [&](const std::string& Name, plana::usize Count = 4u) {
        const std::array<AssetChunkWriteInput, 4> Chunks = {{
            {.ChunkId = ChunkMeshHeader, .Payload = BytesOf(MeshHdr)},
            {.ChunkId = ChunkSubmeshTable, .Payload = BytesOf(Submesh)},
            {.ChunkId = ChunkVertexBase, .Payload = BytesOfArray(Vertices)},
            {.ChunkId = ChunkIndexU32, .Payload = BytesOfArray(Indices)},
        }};
        return Files.Write(Name, AssetKind::Mesh, std::span(Chunks).first(Count));
    };
    const auto Fails = [&](const std::string& Key, std::string_view Reason) {
        const MeshLease Lease = Assets.LoadMeshSync(Key);
        CHECK(Assets.GetState(Lease.Get()) == AssetLoadState::Failed);
        CHECK(Warnings.Logged(Key, Reason));
    };

    const MeshLease GoodMeshLease = Assets.LoadMeshSync(WriteMesh("good_mesh"));
    REQUIRE(Assets.GetMesh(GoodMeshLease.Get()) != nullptr);
    Fails(WriteMesh("no_indices", 3u), "chunk 'IDX0' is missing");

    const std::array<AssetChunkWriteInput, 1> ShortHeader = {{
        {.ChunkId = ChunkMeshHeader, .Payload = BytesOfArray(std::span<const plana::u32>(Indices).first(1u))},
    }};
    Fails(Files.Write("short_mesh_header", AssetKind::Mesh, ShortHeader), "is shorter than its header");

    MeshHdr.TotalVertexCount = 4u;
    Fails(WriteMesh("vertex_count"), "not 4 entries");
    MeshHdr.TotalVertexCount = 3u;

    MeshHdr.BoundingSphere[3] = std::numeric_limits<plana::f32>::infinity();
    Fails(WriteMesh("mesh_bounds"), "the mesh bounds are not finite");
    MeshHdr.BoundingSphere[3] = 0.5f;

    Submesh.LodCount = 0u;
    Fails(WriteMesh("no_lods"), "a submesh has a bad LOD count");
    Submesh.LodCount = 1u;

    Submesh.Lods[0].IndexCount = 2u;
    Fails(WriteMesh("index_range"), "submesh LOD 0 has a bad index range");
    Submesh.Lods[0].IndexCount = 3u;

    MeshHdr.VertexFlags = MeshVertexFlags::HasMorphTargets;
    Fails(WriteMesh("no_morph_targets"), "morph target count is not 1..512");

    MeshHdr.MorphTargetCount = 1u;
    const MorphTargetBinaryDescription Target{.DefaultWeight = std::numeric_limits<plana::f32>::quiet_NaN()};
    const std::vector<MorphDeltaVertexBinary> Deltas(3u);
    const std::array<AssetChunkWriteInput, 6> MorphChunks = {{
        {.ChunkId = ChunkMeshHeader, .Payload = BytesOf(MeshHdr)},
        {.ChunkId = ChunkSubmeshTable, .Payload = BytesOf(Submesh)},
        {.ChunkId = ChunkVertexBase, .Payload = BytesOfArray(Vertices)},
        {.ChunkId = ChunkIndexU32, .Payload = BytesOfArray(Indices)},
        {.ChunkId = ChunkMorphTargetTable, .Payload = BytesOf(Target)},
        {.ChunkId = ChunkVertexMorph, .Payload = BytesOfArray(Deltas)},
    }};
    Fails(Files.Write("morph_weight", AssetKind::Mesh, MorphChunks), "a morph target weight or delta is not finite");
}

TEST_CASE("A broken cooked texture or material logs why it does not load", "[asset]") {
    using namespace plana::asset;
    using plana::core::BytesOf;
    CookedFiles Files;
    AssetManager& Assets = Files.Assets;
    AssetWarnings Warnings;
    TextureHeaderBinaryDescription TextureHdr{};
    TextureHdr.Width = 2u;
    TextureHdr.Height = 2u;
    TextureHdr.PixelFormat = CookedPixelFormat::RGBA8Unorm;
    const std::array<AssetChunkWriteInput, 1> NoMips = {{
        {.ChunkId = ChunkTextureHeader, .Payload = BytesOf(TextureHdr)},
    }};
    const std::string NoMipKey = Files.Write("no_mips", AssetKind::Texture, NoMips);
    const TextureLease NoMipLease = Assets.LoadTextureSync(NoMipKey);
    CHECK_FALSE(Assets.GetTexture(NoMipLease.Get()));
    CHECK(Warnings.Logged(NoMipKey, "the texture has no mip chunks"));

    TextureHdr.Width = 0u;
    const std::string ZeroWidthKey = Files.Write("zero_width", AssetKind::Texture, NoMips);
    const TextureLease ZeroWidthLease = Assets.LoadTextureSync(ZeroWidthKey);
    CHECK_FALSE(Assets.GetTexture(ZeroWidthLease.Get()));
    CHECK(Warnings.Logged(ZeroWidthKey, "pixel format is out of range"));

    const std::array<plana::u8, 8> ShortMaterial{};
    const std::array<AssetChunkWriteInput, 1> MaterialChunks = {{
        {.ChunkId = ChunkMaterialHeader, .Payload = ShortMaterial},
    }};
    const std::string MaterialKey = Files.Write("short_material", AssetKind::Material, MaterialChunks);
    const MaterialLease ShortMaterialLease = Assets.LoadMaterialSync(MaterialKey);
    CHECK_FALSE(Assets.GetMaterial(ShortMaterialLease.Get()));
    CHECK(Warnings.Logged(MaterialKey, "a material header of 8 bytes"));
}

TEST_CASE("A broken cooked skeleton logs why it does not load", "[asset]") {
    using namespace plana::asset;
    using plana::core::BytesOf;
    CookedFiles Files;
    AssetManager& Assets = Files.Assets;
    AssetWarnings Warnings;
    const SkeletonHeaderBinaryDescription SkeletonHdr{.JointCount = 1u};
    SkeletonJointBinaryDescription Joint{};
    const auto WriteSkeleton = [&](const std::string& Name) {
        const std::array<AssetChunkWriteInput, 2> Chunks = {{
            {.ChunkId = ChunkSkeletonHeader, .Payload = BytesOf(SkeletonHdr)},
            {.ChunkId = ChunkSkeletonJoints, .Payload = BytesOf(Joint)},
        }};
        return Files.Write(Name, AssetKind::Skeleton, Chunks);
    };
    const SkeletonLease GoodSkeletonLease = Assets.LoadSkeletonSync(WriteSkeleton("good_skeleton"));
    REQUIRE(Assets.GetSkeleton(GoodSkeletonLease.Get()) != nullptr);

    Joint.ParentIndex = 0;
    const std::string OwnParent = WriteSkeleton("own_parent");
    const SkeletonLease OwnParentLease = Assets.LoadSkeletonSync(OwnParent);
    CHECK_FALSE(Assets.GetSkeleton(OwnParentLease.Get()));
    CHECK(Warnings.Logged(OwnParent, "joint 0 has parent 0"));

    const SkeletonHeaderBinaryDescription TwoJoints{.JointCount = 2u};
    std::array<SkeletonJointBinaryDescription, 2> ChildFirst{};
    ChildFirst[0].ParentIndex = 1;
    ChildFirst[1].ParentIndex = -1;
    const std::array<AssetChunkWriteInput, 2> ChildFirstChunks = {{
        {.ChunkId = ChunkSkeletonHeader, .Payload = BytesOf(TwoJoints)},
        {.ChunkId = ChunkSkeletonJoints, .Payload = BytesOf(ChildFirst)},
    }};
    const std::string ChildFirstKey = Files.Write("child_first", AssetKind::Skeleton, ChildFirstChunks);
    const SkeletonLease ChildFirstLease = Assets.LoadSkeletonSync(ChildFirstKey);
    CHECK_FALSE(Assets.GetSkeleton(ChildFirstLease.Get()));
    CHECK(Warnings.Logged(ChildFirstKey, "joint 0 has parent 1"));

    Joint.ParentIndex = -1;
    Joint.BindScale[1] = std::numeric_limits<plana::f32>::quiet_NaN();
    const std::string BadPose = WriteSkeleton("bad_pose");
    const SkeletonLease BadPoseLease = Assets.LoadSkeletonSync(BadPose);
    CHECK_FALSE(Assets.GetSkeleton(BadPoseLease.Get()));
    CHECK(Warnings.Logged(BadPose, "joint 0 has a bind pose that is not finite"));
}

TEST_CASE("A broken cooked animation logs why it does not load", "[asset]") {
    using namespace plana::asset;
    using plana::core::BytesOf;
    using plana::core::BytesOfArray;
    CookedFiles Files;
    AssetManager& Assets = Files.Assets;
    AssetWarnings Warnings;
    AnimationHeaderBinaryDescription AnimationHdr{
        .DurationSec = 1.0f,
        .ChannelCount = 1u,
        .TotalTimeFloatCount = 2u,
        .TotalValueFloatCount = 6u,
    };
    AnimationChannelBinaryDescription Channel{};
    Channel.SampleCount = 2u;
    std::vector<plana::f32> Times = {0.0f, 1.0f};
    const std::vector<plana::f32> Values(6u, 0.0f);
    std::vector<plana::f32> Cuts;
    const auto WriteAnimation = [&](const std::string& Name) {
        const std::array<AssetChunkWriteInput, 5> Chunks = {{
            {.ChunkId = ChunkAnimationHeader, .Payload = BytesOf(AnimationHdr)},
            {.ChunkId = ChunkAnimationChannels, .Payload = BytesOf(Channel)},
            {.ChunkId = ChunkAnimationTimes, .Payload = BytesOfArray(Times)},
            {.ChunkId = ChunkAnimationValues, .Payload = BytesOfArray(Values)},
            {.ChunkId = ChunkAnimationCuts, .Payload = BytesOfArray(Cuts)},
        }};
        return Files.Write(Name, AssetKind::Animation, Chunks);
    };
    const auto Fails = [&](const std::string& Key, std::string_view Reason) {
        const AnimationLease Lease = Assets.LoadAnimationSync(Key);
        CHECK_FALSE(Assets.GetAnimation(Lease.Get()));
        CHECK(Warnings.Logged(Key, Reason));
    };
    const AnimationLease GoodClipLease = Assets.LoadAnimationSync(WriteAnimation("good_clip"));
    REQUIRE(Assets.GetAnimation(GoodClipLease.Get()) != nullptr);

    Channel.SampleCount = 3u;
    Fails(WriteAnimation("key_range"), "channel 0 has a bad target, arity or key range");
    Channel.SampleCount = 2u;

    Times = {1.0f, 0.0f};
    Fails(WriteAnimation("key_order"), "channel 0 has keys out of time order");
    Times = {0.0f, std::numeric_limits<plana::f32>::infinity()};
    Fails(WriteAnimation("key_time"), "a key time or value is not finite");
    Times = {0.0f, 1.0f};

    Cuts = {0.5f, 0.25f};
    Fails(WriteAnimation("cut_order"), "the cut times are not finite and in order");
    Cuts.clear();

    AnimationHdr.DurationSec = -1.0f;
    Fails(WriteAnimation("negative_duration"), "the duration is not a finite, non-negative time");
}

TEST_CASE("VFS ReadRange and AssetManager ReadChunkAsync stream cooked glTF 2.0 assets cleanly", "[asset][cooker]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_cooker_test");
    const std::filesystem::path SourceGltf =
        plana::test::GetContentDirectory() / "models" / "pbr_test_kit" / "pbr_test_kit.gltf";
    REQUIRE(std::filesystem::exists(SourceGltf));

#if defined(PLANA_HAS_COOKER)
    const std::filesystem::path CookedDirectory = Temporary.Path / "cooked";
    plana::cooker::GltfCookOptions Options{};
    Options.GenerateLods = true;
    Options.GenerateMipmaps = true;
    Options.LogicalPrefix = "engine://models/test_kit";

    const plana::core::Result<plana::cooker::GltfCookSummary> FirstCook =
        plana::cooker::CookGltfFile(SourceGltf.string(), CookedDirectory.string(), Options);
    if (!FirstCook) {
        FAIL("Cook error: " << FirstCook.error().Message);
    }
    REQUIRE(FirstCook->MeshesCooked == 2);
    REQUIRE(FirstCook->MaterialsCooked == 2);
    REQUIRE(FirstCook->TexturesCooked >= 3);

    const plana::core::Result<plana::cooker::GltfCookSummary> SecondCook =
        plana::cooker::CookGltfFile(SourceGltf.string(), CookedDirectory.string(), Options);
    REQUIRE(SecondCook);
    REQUIRE(SecondCook->SkippedUpToDateCount >= 5);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.string();
    Vfs.Initialize(VfsConfig);

    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);

    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const plana::asset::CookedModelEntry* Prefab = Assets.FindModelPrefab("engine://models/test_kit");
    REQUIRE(Prefab != nullptr);
    REQUIRE(Prefab->Nodes.size() == 2);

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

    plana::asset::MeshLease MeshHandle = Assets.LoadMeshAsync("engine://models/test_kit/mesh_1");
    plana::asset::MaterialLease MaterialHandle = Assets.LoadMaterialAsync("engine://models/test_kit/mat_0");
    plana::asset::TextureLease TextureHandle = Assets.LoadTextureAsync("engine://models/test_kit/tex_0_albedo");
    REQUIRE(MeshHandle.HoldsSlot());
    REQUIRE(MaterialHandle.HoldsSlot());
    REQUIRE(TextureHandle.HoldsSlot());

    Assets.WaitAllPending();
    REQUIRE(Assets.GetState(MeshHandle.Get()) == plana::asset::AssetLoadState::Ready);
    REQUIRE(Assets.GetState(MaterialHandle.Get()) == plana::asset::AssetLoadState::Ready);
    REQUIRE(Assets.GetState(TextureHandle.Get()) == plana::asset::AssetLoadState::Ready);

    const auto LoadedMesh = Assets.GetMesh(MeshHandle.Get());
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
                if (SyncHandle.HoldsSlot() && Assets.GetMesh(SyncHandle.Get()) != nullptr) {
                    CallbackLoaded->store(true, std::memory_order_release);
                }
            }
        }
    );
    Jobs.Wait(NestedChunkJob);
    REQUIRE(CallbackLoaded->load(std::memory_order_acquire));

    MeshHandle.Reset();
    MaterialHandle.Reset();
    TextureHandle.Reset();
    REQUIRE(Assets.CollectUnreferenced() == 4u);

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
#endif
}

TEST_CASE("AssetManager rejects corrupted .passet containers and deduplicates alias requests", "[asset][cooker]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_asset_hardening_test");

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.generic_string();
    Vfs.Initialize(VfsConfig);

    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);

    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    plana::core::Json TestManifest = {
        {"schema_version", plana::asset::AssetManifestSchemaVersion},
        {"assets", plana::core::Json::MakeObject()},
    };
    const auto RouteCookedFile = [&](const std::string& Key, const std::string& CookedPath) {
        TestManifest["assets"][Key] = {{"cooked_path", CookedPath}};
        REQUIRE(Vfs.WriteTextAtomic("cooked/asset_manifest.json", plana::core::ToCanonicalJsonText(TestManifest)));
        REQUIRE(Assets.ReloadManifest("cooked/asset_manifest.json"));
    };

    // 1u << MipLevel is undefined from 32 on.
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
    const plana::core::Result<plana::asset::SerializedAssetContainer> BadTextureBytesContainer =
        plana::asset::SerializeAssetContainer(
            plana::asset::AssetKind::Texture,
            plana::core::Uuid::FromName("bad_tex"),
            BadTextureChunks
        );
    REQUIRE(BadTextureBytesContainer.has_value());
    const std::vector<plana::u8>& BadTextureBytes = BadTextureBytesContainer->Bytes;
    REQUIRE(Vfs.WriteBytesAtomic("cooked/bad_mip.passet", BadTextureBytes));
    RouteCookedFile("engine://test/bad_mip", "cooked/bad_mip.passet");

    const auto BadTextureHandle = Assets.LoadTextureSync("engine://test/bad_mip");
    REQUIRE(BadTextureHandle.HoldsSlot());
    REQUIRE(Assets.GetState(BadTextureHandle.Get()) == plana::asset::AssetLoadState::Failed);
    REQUIRE(Assets.GetTexture(BadTextureHandle.Get()) == nullptr);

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
    BadSub.Lods[0] = {.FirstIndex = 0, .IndexCount = 3, .SimplifyErrorRelative = 0.0f};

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
    const plana::core::Result<plana::asset::SerializedAssetContainer> BadMeshBytesContainer =
        plana::asset::SerializeAssetContainer(
            plana::asset::AssetKind::Mesh,
            plana::core::Uuid::FromName("bad_mesh"),
            BadMeshChunks
        );
    REQUIRE(BadMeshBytesContainer.has_value());
    const std::vector<plana::u8>& BadMeshBytes = BadMeshBytesContainer->Bytes;
    REQUIRE(Vfs.WriteBytesAtomic("cooked/bad_mesh.passet", BadMeshBytes));
    RouteCookedFile("engine://test/bad_mesh", "cooked/bad_mesh.passet");

    const auto BadMeshHandle = Assets.LoadMeshSync("engine://test/bad_mesh");
    REQUIRE(BadMeshHandle.HoldsSlot());
    REQUIRE(Assets.GetState(BadMeshHandle.Get()) == plana::asset::AssetLoadState::Failed);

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
    REQUIRE(ForgedHandle.HoldsSlot());
    REQUIRE(Assets.GetState(ForgedHandle.Get()) == plana::asset::AssetLoadState::Failed);

    const plana::asset::SkeletonHeaderBinaryDescription RigSkeletonHdr{.JointCount = 1u};
    const plana::asset::SkeletonJointBinaryDescription RigRootJoint{};
    const std::string BrokenRigText = "not rig json";
    const std::array<plana::asset::AssetChunkWriteInput, 3> BrokenRigChunks = {{
        {.ChunkId = plana::asset::ChunkSkeletonHeader,
         .Payload =
             std::span<const plana::u8>(reinterpret_cast<const plana::u8*>(&RigSkeletonHdr), sizeof(RigSkeletonHdr))},
        {.ChunkId = plana::asset::ChunkSkeletonJoints,
         .Payload =
             std::span<const plana::u8>(reinterpret_cast<const plana::u8*>(&RigRootJoint), sizeof(RigRootJoint))},
        {.ChunkId = plana::asset::ChunkSkeletonMmdRig,
         .Payload = std::span<const plana::u8>(
             reinterpret_cast<const plana::u8*>(BrokenRigText.data()),
             BrokenRigText.size()
         )},
    }};
    const plana::core::Result<plana::asset::SerializedAssetContainer> BrokenRigBytesContainer =
        plana::asset::SerializeAssetContainer(
            plana::asset::AssetKind::Skeleton,
            plana::core::Uuid::FromName("broken_rig"),
            BrokenRigChunks
        );
    REQUIRE(BrokenRigBytesContainer.has_value());
    const std::vector<plana::u8>& BrokenRigBytes = BrokenRigBytesContainer->Bytes;
    REQUIRE(Vfs.WriteBytesAtomic("cooked/broken_rig.passet", BrokenRigBytes));
    RouteCookedFile("engine://test/broken_rig", "cooked/broken_rig.passet");
    const plana::asset::SkeletonLease BrokenRigSkeleton = Assets.LoadSkeletonSync("engine://test/broken_rig");
    REQUIRE(BrokenRigSkeleton.HoldsSlot());
    CHECK(Assets.GetState(BrokenRigSkeleton.Get()) == plana::asset::AssetLoadState::Failed);

#if defined(PLANA_HAS_COOKER)
    plana::cooker::DecodedImageRgba OddImage{};
    OddImage.Width = 5;
    OddImage.Height = 3;
    OddImage.PixelsRgba8.assign(5ULL * 3ULL * 4ULL, 0u);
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
    REQUIRE(CookedOdd);
    const std::string CookedRelative = "cooked/" + CookedOdd->ContentHash.ToString() + ".passet";
    REQUIRE(Vfs.WriteBytesAtomic(CookedRelative, CookedOdd->ContainerBytes));

    RouteCookedFile("engine://textures/odd", CookedRelative);

    plana::asset::TextureLease H1 = Assets.LoadTextureAsync("engine://textures/odd");
    REQUIRE(H1.HoldsSlot());
    CHECK_FALSE(Assets.LoadTextureAsync(CookedOdd->ContentHash.ToString()).HoldsSlot());
    CHECK_FALSE(Assets.LoadTextureAsync("textures/odd").HoldsSlot());
    CHECK_FALSE(Assets.LoadTextureAsync("engine://textures\\odd").HoldsSlot());
    REQUIRE(Assets.GetRefCount(H1.Get()) == 1u);
    Assets.WaitAllPending();

    const auto LoadedOdd = Assets.GetTexture(H1.Get());
    REQUIRE(LoadedOdd != nullptr);
    REQUIRE(LoadedOdd->Mips.size() >= 3u);
    REQUIRE(LoadedOdd->Mips.back().Pixels[0] > 30u);

    RouteCookedFile("engine://textures/odd_alias", CookedRelative);
    const plana::asset::TextureLease Alias = Assets.LoadTextureSync("engine://textures/odd_alias");
    CHECK(Alias.Get() == H1.Get());

    H1.Reset();
#endif

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
}

namespace {

template <typename HandleType, typename DataType>
struct AssetKindApi {
    using LeaseType = plana::asset::AssetLease<HandleType>;
    const char* Name;
    LeaseType (plana::asset::AssetManager::*RegisterMemory)(std::string_view, DataType);
    LeaseType (plana::asset::AssetManager::*LoadAsync)(std::string_view);
    LeaseType (plana::asset::AssetManager::*LoadSync)(std::string_view);
};

template <typename HandleType, typename DataType>
void CheckAssetKindCacheContract(plana::asset::AssetManager& Assets, const AssetKindApi<HandleType, DataType>& Api) {
    using plana::asset::AssetLoadState;
    using LeaseType = plana::asset::AssetLease<HandleType>;
    INFO("asset kind: " << Api.Name);
    const std::string MemoryKey = std::string("engine://memory/") + Api.Name;

    LeaseType First = (Assets.*Api.RegisterMemory)(MemoryKey, DataType{});
    REQUIRE(First.HoldsSlot());
    const HandleType FirstHandle = First.Get();
    CHECK(Assets.GetState(FirstHandle) == AssetLoadState::Ready);
    CHECK(Assets.GetRefCount(FirstHandle) == 1u);
    {
        const LeaseType Again = (Assets.*Api.LoadAsync)(MemoryKey);
        CHECK(Again.Get() == FirstHandle);
        const std::vector<LeaseType> Copies{First};
        CHECK(Copies.front().Get() == FirstHandle);
        CHECK(Assets.GetRefCount(FirstHandle) == 3u);
    }
    CHECK(Assets.GetRefCount(FirstHandle) == 1u);

    LeaseType Second = (Assets.*Api.RegisterMemory)(MemoryKey, DataType{});
    REQUIRE(Second.HoldsSlot());
    const HandleType SecondHandle = Second.Get();
    CHECK_FALSE(SecondHandle == FirstHandle);
    CHECK(Assets.GetState(FirstHandle) == AssetLoadState::Unloaded);
    CHECK(Assets.GetRefCount(FirstHandle) == 0u);
    CHECK(Assets.GetRefCount(SecondHandle) == 1u);

    First.Reset();
    CHECK(Assets.GetRefCount(SecondHandle) == 1u);
    Second.Reset();
    CHECK(Assets.GetRefCount(SecondHandle) == 0u);
    CHECK(Assets.CollectUnreferenced() == 1u);
    CHECK(Assets.GetState(SecondHandle) == AssetLoadState::Unloaded);

    const std::string MissingKey = std::string("engine://missing/") + Api.Name;
    {
        Assets.Wait(HandleType{});
        const LeaseType Missing = (Assets.*Api.LoadAsync)(MissingKey);
        REQUIRE(Missing.HoldsSlot());
        Assets.Wait(Missing.Get());
        CHECK(Assets.GetState(Missing.Get()) == AssetLoadState::Failed);
        const LeaseType MissingAgain = (Assets.*Api.LoadSync)(MissingKey);
        CHECK(MissingAgain.Get() == Missing.Get());
        CHECK(Assets.GetRefCount(Missing.Get()) == 2u);
        CHECK(Assets.CollectUnreferenced() == 0u);
    }
    CHECK(Assets.CollectUnreferenced() == 1u);
}

}  // namespace

TEST_CASE("AssetManager applies one cache contract to every asset kind", "[asset]") {
    using plana::asset::AssetManager;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary("plana_asset_table_contract_test");
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.generic_string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::MeshAssetHandle, plana::asset::MeshAssetData>{
            .Name = "mesh",
            .RegisterMemory = &AssetManager::RegisterMemoryMesh,
            .LoadAsync = &AssetManager::LoadMeshAsync,
            .LoadSync = &AssetManager::LoadMeshSync,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::TextureAssetHandle, plana::asset::TextureAssetData>{
            .Name = "texture",
            .RegisterMemory = &AssetManager::RegisterMemoryTexture,
            .LoadAsync = &AssetManager::LoadTextureAsync,
            .LoadSync = &AssetManager::LoadTextureSync,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::MaterialAssetHandle, plana::asset::MaterialAssetData>{
            .Name = "material",
            .RegisterMemory = &AssetManager::RegisterMemoryMaterial,
            .LoadAsync = &AssetManager::LoadMaterialAsync,
            .LoadSync = &AssetManager::LoadMaterialSync,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::SkeletonAssetHandle, plana::asset::SkeletonAssetData>{
            .Name = "skeleton",
            .RegisterMemory = &AssetManager::RegisterMemorySkeleton,
            .LoadAsync = &AssetManager::LoadSkeletonAsync,
            .LoadSync = &AssetManager::LoadSkeletonSync,
        }
    );
    CheckAssetKindCacheContract(
        Assets,
        AssetKindApi<plana::asset::AnimationAssetHandle, plana::asset::AnimationAssetData>{
            .Name = "animation",
            .RegisterMemory = &AssetManager::RegisterMemoryAnimation,
            .LoadAsync = &AssetManager::LoadAnimationAsync,
            .LoadSync = &AssetManager::LoadAnimationSync,
        }
    );

    CHECK(Assets.Inspect().Find("alive_meshes")->AsU64() == 0u);
    CHECK(Assets.Inspect().Find("alive_animations")->AsU64() == 0u);

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
}

TEST_CASE("AssetManager fails the requests its job system refuses and still shuts down", "[asset]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::u32 RefusedDispatches = 0;
    plana::core::SetAssertionHandler([&RefusedDispatches](const plana::core::AssertionInfo&) {
        ++RefusedDispatches;
        return plana::core::AssertionAction::Ignore;
    });
    const plana::core::ScopeExit RestoreHandler([] {
        plana::core::ResetAssertionHandler();
    });

    plana::test::ScopedTemporaryDirectory Temporary("plana_asset_refused_dispatch_test");
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.generic_string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    Jobs.Shutdown();

    const auto CheckRefusedLoad = [&Assets](auto LoadAsync) {
        CHECK_FALSE((Assets.*LoadAsync)("").HoldsSlot());
        const auto Lease = (Assets.*LoadAsync)("engine://refused/asset");
        REQUIRE(Lease.HoldsSlot());
        CHECK(Assets.GetState(Lease.Get()) == plana::asset::AssetLoadState::Failed);
        CHECK(Assets.GetPendingAsyncCount() == 0u);
    };
    using plana::asset::AssetManager;
    CheckRefusedLoad(&AssetManager::LoadMeshAsync);
    CheckRefusedLoad(&AssetManager::LoadTextureAsync);
    CheckRefusedLoad(&AssetManager::LoadMaterialAsync);
    CheckRefusedLoad(&AssetManager::LoadSkeletonAsync);
    CheckRefusedLoad(&AssetManager::LoadAnimationAsync);

    bool CallbackRan = false;
    plana::asset::ChunkReadResult Chunk{.Success = true};
    const plana::core::JobHandle ChunkJob = Assets.ReadChunkAsync(
        "engine://refused/asset",
        16,
        8,
        [&CallbackRan, &Chunk](plana::asset::ChunkReadResult&& Result) {
            CallbackRan = true;
            Chunk = std::move(Result);
        }
    );
    CHECK_FALSE(ChunkJob.IsValid());
    CHECK(CallbackRan);
    CHECK_FALSE(Chunk.Success);
    CHECK(Chunk.OffsetBytes == 16u);
    CHECK(Assets.GetPendingAsyncCount() == 0u);
    CHECK(RefusedDispatches == 6u);

    Assets.Shutdown();
    CHECK_FALSE(Assets.LoadMeshAsync("engine://refused/asset").HoldsSlot());
    Vfs.Shutdown();
}

TEST_CASE("AssetManager says why a manifest does not load", "[asset]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_asset_manifest_reasons");
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.generic_string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    CHECK(plana::test::FailureMessage(Assets.ReloadManifest()).find("only once initialized") != std::string::npos);
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    CHECK(
        plana::test::FailureMessage(Assets.ReloadManifest("cooked/missing.json")) ==
        "asset manifest: 'cooked/missing.json': file not found"
    );
    REQUIRE(Vfs.WriteTextAtomic("cooked/old.json", R"({"schema_version": 1, "assets": {}, "models": {}})"));
    CHECK(
        plana::test::FailureMessage(Assets.ReloadManifest("cooked/old.json"))
            .starts_with("asset manifest 'cooked/old.json' is schema_version 1 (expected ")
    );
    REQUIRE(Vfs.WriteTextAtomic("cooked/broken.json", R"({"schema_version": 2, "assets": 3, "models": {}})"));
    CHECK(
        plana::test::FailureMessage(Assets.ReloadManifest("cooked/broken.json"))
            .starts_with("malformed asset manifest 'cooked/broken.json': ")
    );
    Assets.Shutdown();
    Vfs.Shutdown();
}

TEST_CASE("AssetManager reads the cooked manifest and rejects a malformed one", "[asset]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_asset_manifest_test");
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = Temporary.Path.generic_string();
    Vfs.Initialize(VfsConfig);
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const plana::core::Json Manifest = plana::test::ParseJsonText(R"({
        "schema_version": 2,
        "assets": {
            "engine://models/kit/mesh0": {"cooked_path": "cooked/mesh0.passet", "content_hash": "h", "kind": "Mesh"},
            "engine://models/kit/avatar": "cooked/kit.avatar.json"
        },
        "models": {
            "engine://models/kit": {
                "skeleton": "engine://models/kit/skeleton",
                "animations": ["engine://models/kit/anim_Idle"],
                "nodes": [
                    {"name": "Body", "mesh": "engine://models/kit/mesh0",
                     "matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 2,3,4,1], "materials": ["engine://models/kit/mat0"]},
                    {"name": "Hat", "mesh": "engine://models/kit/mesh1", "skeleton": "engine://models/kit/skeleton_b"}
                ]
            }
        }
    })");
    REQUIRE(Manifest["schema_version"] == plana::asset::AssetManifestSchemaVersion);
    REQUIRE(Vfs.WriteTextAtomic("cooked/asset_manifest.json", plana::core::ToCompactJsonText(Manifest)));
    REQUIRE(Assets.ReloadManifest("cooked/asset_manifest.json"));
    CHECK(Assets.ResolveCookedPath("engine://models/kit/mesh0") == "cooked/mesh0.passet");
    CHECK(Assets.ResolveCookedPath("engine://models/kit/avatar") == "cooked/kit.avatar.json");
    const plana::asset::CookedModelEntry* Kit = Assets.FindModelPrefab("engine://models/kit");
    REQUIRE(Kit != nullptr);
    CHECK(Kit->AnimationLogicalPaths == std::vector<std::string>{"engine://models/kit/anim_Idle"});
    REQUIRE(Kit->Nodes.size() == 2u);
    CHECK(Kit->Nodes[0].LocalToModel[3][0] == 2.0f);
    CHECK(Kit->Nodes[0].LocalToModel[3][2] == 4.0f);
    CHECK(Kit->Nodes[0].LocalToModel[0][3] == 0.0f);
    CHECK(Kit->Nodes[0].MaterialSlotPaths == std::vector<std::string>{"engine://models/kit/mat0"});
    CHECK(Kit->Nodes[0].SkeletonLogicalPath == "engine://models/kit/skeleton");
    CHECK(Kit->Nodes[1].SkeletonLogicalPath == "engine://models/kit/skeleton_b");
    CHECK(Kit->Nodes[1].LocalToModel == plana::core::Mat4{1.0f});

    const auto RejectsManifest = [&](std::string_view Pointer, const plana::core::Json& Value) {
        plana::core::Json Broken = Manifest;
        plana::core::Json* Target = &Broken;
        for (plana::usize Start = 1; Start <= Pointer.size();) {
            const plana::usize End = std::min(Pointer.find('/', Start), Pointer.size());
            std::string Token(Pointer.substr(Start, End - Start));
            for (plana::usize Tilde = Token.find('~'); Tilde != std::string::npos; Tilde = Token.find('~', Tilde + 1)) {
                Token.replace(Tilde, 2, Token[Tilde + 1] == '1' ? "/" : "~");
            }
            Target = Target->IsArray() ? &(*Target)[static_cast<plana::usize>(std::stoull(Token))] : &(*Target)[Token];
            Start = End + 1;
        }
        *Target = Value;
        REQUIRE(Vfs.WriteTextAtomic("cooked/broken_manifest.json", plana::core::ToCompactJsonText(Broken)));
        return !Assets.ReloadManifest("cooked/broken_manifest.json");
    };
    const plana::test::ScopedConsoleSilence Silence;
    CHECK(RejectsManifest("/schema_version", 1));
    CHECK(RejectsManifest("/schema_version", "2"));
    CHECK(RejectsManifest("/models/engine:~1~1models~1kit/nodes/0/matrix", plana::core::Json::MakeArray({1, 0, 0})));
    CHECK(RejectsManifest("/models/engine:~1~1models~1kit/nodes/0/colour", "red"));
    CHECK(RejectsManifest("/models/engine:~1~1models~1kit/nodes", 3));
    CHECK(RejectsManifest("/assets/engine:~1~1models~1kit~1mesh0/cooked_path", 7));
    CHECK(RejectsManifest("/assets/engine:~1~1models~1kit~1mesh2", plana::core::Json{{"kind", "Mesh"}}));
    plana::core::Json NoNodes = Manifest;
    NoNodes["models"]["engine://models/kit"].Erase("nodes");
    REQUIRE(Vfs.WriteTextAtomic("cooked/broken_manifest.json", plana::core::ToCompactJsonText(NoNodes)));
    CHECK_FALSE(Assets.ReloadManifest("cooked/broken_manifest.json"));
    CHECK(Assets.ResolveCookedPath("engine://models/kit/mesh0") == "cooked/mesh0.passet");

    plana::core::Json Recooked = Manifest;
    Recooked["models"]["engine://models/kit"]["skeleton"] = "engine://models/kit/skeleton_v2";
    REQUIRE(Vfs.WriteTextAtomic("cooked/asset_manifest.json", plana::core::ToCompactJsonText(Recooked)));
    REQUIRE(Assets.ReloadManifest("cooked/asset_manifest.json"));
    const plana::asset::CookedModelEntry* RecookedKit = Assets.FindModelPrefab("engine://models/kit");
    REQUIRE(RecookedKit != nullptr);
    CHECK(RecookedKit != Kit);
    CHECK(RecookedKit->SkeletonLogicalPath == "engine://models/kit/skeleton_v2");
    CHECK(Kit->SkeletonLogicalPath == "engine://models/kit/skeleton");
    CHECK(Kit->Nodes[0].SkeletonLogicalPath == "engine://models/kit/skeleton");

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
}

TEST_CASE("AssetManager Wait finishes one handle without waiting on unrelated jobs and reads once", "[asset]") {
    using namespace plana::asset;
    using plana::core::BytesOf;
    using plana::core::BytesOfArray;

    plana::test::ScopedTemporaryDirectory Temporary("plana_asset_single_wait_test");
    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.CustomContentRoot = Temporary.Path.generic_string()});
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    const plana::core::ScopeExit ShutDown([&] {
        Assets.Shutdown();
        Jobs.Shutdown();
        Vfs.Shutdown();
    });

    MeshHeaderBinaryDescription MeshHdr{};
    MeshHdr.TotalVertexCount = 3u;
    MeshHdr.TotalIndexCount = 3u;
    MeshHdr.SubmeshCount = 1u;
    SubmeshBinaryDescription Submesh{};
    Submesh.VertexCount = 3u;
    Submesh.Lods[0] = {.FirstIndex = 0u, .IndexCount = 3u, .SimplifyErrorRelative = 0.0f};
    const std::vector<PbrStaticVertex> Vertices(3u);
    const std::vector<plana::u32> Indices = {0u, 1u, 2u};
    const std::array<AssetChunkWriteInput, 4> Chunks = {{
        {.ChunkId = ChunkMeshHeader, .Payload = BytesOf(MeshHdr)},
        {.ChunkId = ChunkSubmeshTable, .Payload = BytesOf(Submesh)},
        {.ChunkId = ChunkVertexBase, .Payload = BytesOfArray(Vertices)},
        {.ChunkId = ChunkIndexU32, .Payload = BytesOfArray(Indices)},
    }};
    const plana::core::Result<SerializedAssetContainer> Container =
        SerializeAssetContainer(AssetKind::Mesh, plana::core::Uuid::FromName("single_read_mesh"), Chunks);
    REQUIRE(Container.has_value());
    REQUIRE(Vfs.WriteBytesAtomic("cooked/single_read_mesh.passet", Container->Bytes));
    const plana::core::Json Manifest = {
        {"schema_version", AssetManifestSchemaVersion},
        {"assets", {{"engine://test/single_read_mesh", {{"cooked_path", "cooked/single_read_mesh.passet"}}}}},
    };
    REQUIRE(Vfs.WriteTextAtomic("cooked/asset_manifest.json", plana::core::ToCanonicalJsonText(Manifest)));
    REQUIRE(Assets.ReloadManifest("cooked/asset_manifest.json"));

    std::latch BlockerStarted(1);
    std::latch ReleaseBlocker(1);
    const plana::core::JobHandle UnrelatedChunkJob =
        Assets
            .ReadChunkAsync("cooked/single_read_mesh.passet", 0, sizeof(AssetContainerHeader), [&](ChunkReadResult&&) {
                BlockerStarted.count_down();
                ReleaseBlocker.wait();
            });
    REQUIRE(UnrelatedChunkJob.IsValid());
    BlockerStarted.wait();

    const std::optional<plana::u64> ReadsBefore = Vfs.Inspect()["read_count"].AsU64();
    const std::optional<plana::u64> RangeReadsBefore = Vfs.Inspect()["range_read_count"].AsU64();
    REQUIRE(ReadsBefore.has_value());
    REQUIRE(RangeReadsBefore.has_value());
    if (!ReadsBefore.has_value() || !RangeReadsBefore.has_value()) {
        return;
    }

    const MeshLease Mesh = Assets.LoadMeshAsync("engine://test/single_read_mesh");
    REQUIRE(Mesh.HoldsSlot());
    Assets.Wait(Mesh.Get());

    CHECK(Assets.GetState(Mesh.Get()) == AssetLoadState::Ready);
    CHECK(Assets.GetMesh(Mesh.Get()) != nullptr);
    CHECK_FALSE(UnrelatedChunkJob.IsComplete());
    CHECK(Vfs.Inspect()["read_count"].AsU64() == *ReadsBefore + 1u);
    CHECK(Vfs.Inspect()["range_read_count"].AsU64() == *RangeReadsBefore);

    ReleaseBlocker.count_down();
    Assets.WaitAllPending();
    CHECK(UnrelatedChunkJob.IsComplete());
}

TEST_CASE("AssetLease and glm vectors reject accidental implicit conversions", "[asset][guardrails]") {
    using plana::asset::MeshAssetHandle;
    using plana::asset::MeshLease;
    static_assert(!std::is_convertible_v<MeshLease, MeshAssetHandle>);
    static_assert(!std::is_convertible_v<const MeshLease&, MeshAssetHandle>);
    static_assert(requires(const MeshLease& Lease) {
        { Lease.Get() } -> std::same_as<MeshAssetHandle>;
    });
    constexpr auto CanGetFromRvalue = []<typename LeaseType>() {
        return requires(LeaseType&& Lease) { std::move(Lease).Get(); };
    };
    static_assert(!CanGetFromRvalue.template operator()<MeshLease>());

    static_assert(!std::is_convertible_v<plana::core::Vec2, plana::core::DVec2>);
    static_assert(!std::is_convertible_v<plana::core::DVec3, plana::core::Vec3>);
    SUCCEED();
}
