#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/world/Components.h"

TEST_CASE("Uuid deterministic seed generation, name hashing, and string round-trip", "[core][uuid]") {
    using plana::core::Uuid;

    const Uuid DefaultInvalid{};
    REQUIRE_FALSE(DefaultInvalid.IsValid());

    const Uuid SeedA1 = Uuid::FromSeed(0x1234ULL, 1);
    const Uuid SeedA1Repeat = Uuid::FromSeed(0x1234ULL, 1);
    const Uuid SeedA2 = Uuid::FromSeed(0x1234ULL, 2);
    REQUIRE(SeedA1.IsValid());
    REQUIRE(SeedA1 == SeedA1Repeat);
    REQUIRE(SeedA1 != SeedA2);

    const std::string Formatted = SeedA1.ToString();
    REQUIRE(Formatted.size() == 36);
    REQUIRE(Formatted[8] == '-');
    REQUIRE(Formatted[13] == '-');
    REQUIRE(Formatted[18] == '-');
    REQUIRE(Formatted[23] == '-');

    Uuid Parsed{};
    REQUIRE(Uuid::TryParse(Formatted, Parsed));
    REQUIRE(Parsed == SeedA1);

    const Uuid Named1 = Uuid::FromName("scenes/default_sandbox.scene.json");
    const Uuid Named2 = Uuid::FromName("scenes/default_sandbox.scene.json");
    const Uuid NamedOther = Uuid::FromName("scenes/other.scene.json");
    REQUIRE(Named1 == Named2);
    REQUIRE(Named1 != NamedOther);

    Uuid Bad{};
    REQUIRE_FALSE(Uuid::TryParse("not-a-valid-uuid", Bad));
}

TEST_CASE("Reflection TypeDescriptor serializes, partial-patches, and builds JSON Schema", "[core][reflection]") {
    using plana::world::ShadingModelOverride;
    using plana::world::StaticMeshComponent;
    using plana::world::TransformComponent;

    TransformComponent Transform{};
    Transform.Position = plana::core::WorldPosition64{125000.5, -42.25, 987654.125};
    Transform.Scale = plana::core::Vec3{2.0f, 3.0f, 4.0f};

    const auto& TransformDescription = TransformComponent::DescribeType();
    const nlohmann::json Serialized = TransformDescription.SerializeToJson(&Transform);
    REQUIRE(Serialized["position"][0].get<double>() == Catch::Approx(125000.5).margin(1e-9));
    REQUIRE(Serialized["position"][2].get<double>() == Catch::Approx(987654.125).margin(1e-9));

    // Partial field patch preserves unmentioned fields (e.g. Scale).
    std::string Error;
    const nlohmann::json Patch = {
        {"position", {-10.0, 5.0, 20.0}},
    };
    REQUIRE(TransformDescription.PatchFromJson(&Transform, Patch, Error));
    REQUIRE(Transform.Position.X == Catch::Approx(-10.0));
    REQUIRE(Transform.Position.Y == Catch::Approx(5.0));
    REQUIRE(Transform.Position.Z == Catch::Approx(20.0));
    REQUIRE(Transform.Scale == plana::core::Vec3{2.0f, 3.0f, 4.0f});

    // Reject unknown field names cleanly.
    const nlohmann::json InvalidPatch = {{"non_existent_field", 123}};
    REQUIRE_FALSE(TransformDescription.PatchFromJson(&Transform, InvalidPatch, Error));
    REQUIRE_FALSE(Error.empty());

    // Enum reflection & JSON Schema generation.
    StaticMeshComponent Mesh{};
    const auto& MeshDescription = StaticMeshComponent::DescribeType();
    REQUIRE(MeshDescription.PatchFromJson(&Mesh, {{"shading_override", "Toon"}, {"visible", false}}, Error));
    REQUIRE(Mesh.ShadingOverride == ShadingModelOverride::Toon);
    REQUIRE_FALSE(Mesh.Visible);

    const nlohmann::json Schema = MeshDescription.BuildJsonSchema();
    REQUIRE(Schema["type"] == "object");
    REQUIRE(Schema["properties"]["shading_override"]["enum"].size() == 4);

    // Transactional rollback: if any field in a multi-field patch fails validation (e.g. out-of-
    // range integer, unknown enum, or non-finite Vec4), earlier fields must NOT be mutated!
    Mesh.ShadingOverride = ShadingModelOverride::FromMaterial;
    Mesh.TintColor = plana::core::Vec4{0.2f, 0.4f, 0.6f, 1.0f};
    Mesh.Visible = true;
    const nlohmann::json AtomicBadEnumPatch = {
        {"visible", false},
        {"shading_override", "InvalidNonExistentShading"},
    };
    REQUIRE_FALSE(MeshDescription.PatchFromJson(&Mesh, AtomicBadEnumPatch, Error));
    REQUIRE(Mesh.Visible == true);
    REQUIRE(Mesh.ShadingOverride == ShadingModelOverride::FromMaterial);

    const nlohmann::json AtomicOverflowVectorPatch = {
        {"visible", false},
        {"tint_color", {1.0e300, 1.0, 1.0, 1.0}},
    };
    REQUIRE_FALSE(MeshDescription.PatchFromJson(&Mesh, AtomicOverflowVectorPatch, Error));
    REQUIRE(Mesh.Visible == true);
    REQUIRE(Mesh.TintColor == plana::core::Vec4{0.2f, 0.4f, 0.6f, 1.0f});

    // Strict integer range checks reject silent truncation/wraparound.
    plana::i32 Signed32 = 7;
    REQUIRE_FALSE(plana::core::FieldCodec<plana::i32>::FromJson(nlohmann::json(5000000000LL), Signed32, Error));
    REQUIRE(Signed32 == 7);
    plana::u32 Unsigned32 = 9u;
    REQUIRE_FALSE(plana::core::FieldCodec<plana::u32>::FromJson(nlohmann::json(5000000000ULL), Unsigned32, Error));
    REQUIRE(Unsigned32 == 9u);
}

TEST_CASE("Reflected JSON keys are the snake_case of the C++ member name", "[core][reflection]") {
    using plana::core::JsonKeyFromCppName;
    CHECK(JsonKeyFromCppName("Enabled") == "enabled");
    CHECK(JsonKeyFromCppName("ChassisMassKg") == "chassis_mass_kg");
    CHECK(JsonKeyFromCppName("ArcadeDriveAccelerationMps2") == "arcade_drive_acceleration_mps2");
    CHECK(JsonKeyFromCppName("Vec3Value") == "vec3_value");
    CHECK(JsonKeyFromCppName("HDRScale") == "hdr_scale");
    CHECK(JsonKeyFromCppName("RampSkin.DeepShadowTint") == "ramp_skin_deep_shadow_tint");

    // Only the JSON key is accepted in a patch; the C++ name is not a second spelling.
    plana::world::TransformComponent Transform{};
    std::string Error;
    CHECK_FALSE(
        plana::world::TransformComponent::DescribeType().PatchFromJson(&Transform, {{"Scale", {1.0, 1.0, 1.0}}}, Error)
    );
    CHECK(
        plana::world::TransformComponent::DescribeType().PatchFromJson(&Transform, {{"scale", {1.0, 1.0, 1.0}}}, Error)
    );
}

namespace {

enum class SampleEnumWithCount : plana::u8 {
    First = 0,
    Second = 1,
    Count = 2,
};

}  // namespace

TEST_CASE("Enum names come from the enumerators and leave out the Count sentinel", "[core][reflection]") {
    using plana::core::EnumFromName;
    using plana::core::EnumName;
    using plana::core::EnumValues;

    REQUIRE(EnumValues<SampleEnumWithCount>.size() == 2u);
    CHECK(EnumValues<SampleEnumWithCount>[0] == SampleEnumWithCount::First);
    CHECK(EnumValues<SampleEnumWithCount>[1] == SampleEnumWithCount::Second);
    CHECK(EnumName(SampleEnumWithCount::Second) == "Second");
    CHECK(EnumName(SampleEnumWithCount::Count).empty());
    CHECK(EnumName(static_cast<SampleEnumWithCount>(7)).empty());
    CHECK(EnumFromName<SampleEnumWithCount>("First") == std::optional{SampleEnumWithCount::First});
    CHECK_FALSE(EnumFromName<SampleEnumWithCount>("Count").has_value());
    CHECK_FALSE(EnumFromName<SampleEnumWithCount>("first").has_value());

    // A reflected enum field lists every enumerator, reads back names and accepts only names.
    using plana::world::ShadingModelOverride;
    using plana::world::StaticMeshComponent;
    const plana::core::TypeDescriptor& Description = StaticMeshComponent::DescribeType();
    const nlohmann::json Schema = Description.BuildJsonSchema();
    const auto Names = Schema["properties"]["shading_override"]["enum"].get<std::vector<std::string>>();
    REQUIRE(Names.size() == EnumValues<ShadingModelOverride>.size());
    for (const ShadingModelOverride Value : EnumValues<ShadingModelOverride>) {
        CHECK(std::ranges::find(Names, std::string(EnumName(Value))) != Names.end());
    }

    StaticMeshComponent Mesh{};
    Mesh.ShadingOverride = ShadingModelOverride::Unlit;
    CHECK(Description.SerializeToJson(&Mesh)["shading_override"] == "Unlit");
    std::string Error;
    CHECK_FALSE(Description.PatchFromJson(&Mesh, {{"shading_override", 1}}, Error));
    CHECK(Mesh.ShadingOverride == ShadingModelOverride::Unlit);
}

TEST_CASE("VirtualFileSystem ListFiles optionally recurses into subdirectories", "[platform][vfs]") {
    const std::filesystem::path TemporaryDirectory =
        plana::test::MakeUniqueTemporaryPath("plana_vfs_list_recursive_test");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryDirectory, Ec);
    std::filesystem::create_directories(TemporaryDirectory, Ec);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.CustomContentRoot = TemporaryDirectory.generic_string();
    REQUIRE(Vfs.Initialize(Config));

    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/source_b/asset/b.scene.json", "{}"));
    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/source_a/a.scene.json", "{}"));
    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/top.scene.json", "{}"));
    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/source_a/readme.txt", "x"));
    REQUIRE(std::filesystem::exists(TemporaryDirectory / "vfs_list_test" / "top.scene.json"));

    // Results keep the query's engine:// prefix and read back the same files.
    const std::vector<std::string> Flat = Vfs.ListFiles("engine://vfs_list_test", ".scene.json");
    REQUIRE(Flat == std::vector<std::string>{"engine://vfs_list_test/top.scene.json"});
    std::string FlatText;
    REQUIRE(Vfs.ReadText(Flat.front(), FlatText));
    REQUIRE(FlatText == "{}");

    const std::vector<std::string> Deep = Vfs.ListFiles("engine://vfs_list_test", ".scene.json", true);
    REQUIRE(
        Deep ==
        std::vector<std::string>{
            "engine://vfs_list_test/source_a/a.scene.json",
            "engine://vfs_list_test/source_b/asset/b.scene.json",
            "engine://vfs_list_test/top.scene.json",
        }
    );
    REQUIRE(Vfs.ListFiles("engine://missing_dir", ".scene.json", true).empty());

    // Content files have no prefix-less spelling: a bare directory lists nothing, a bare file does not resolve
    // into the content root, and 'engine/x' / '/engine/x' are not aliases for 'engine://x'.
    REQUIRE(Vfs.ListFiles("vfs_list_test", ".scene.json").empty());
    REQUIRE(Vfs.ResolveMountedReadPath("vfs_list_test/top.scene.json").empty());
    REQUIRE(Vfs.ResolveMountedReadPath("engine/vfs_list_test/top.scene.json").empty());
    REQUIRE(Vfs.ResolveMountedReadPath("/engine/vfs_list_test/top.scene.json").empty());
    REQUIRE(Vfs.ResolveMountedWritePath("vfs_list_test/new.scene.json").empty());
    REQUIRE_FALSE(Vfs.ResolveMountedReadPath("engine://vfs_list_test/top.scene.json").empty());

    std::filesystem::remove_all(TemporaryDirectory, Ec);
}

TEST_CASE("VirtualFileSystem logical mounts, atomic writes, and FileWatcher detection", "[platform][vfs][hotreload]") {
    const std::filesystem::path TemporaryDirectory = plana::test::MakeUniqueTemporaryPath("plana_m2_vfs_test");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryDirectory, Ec);
    std::filesystem::create_directories(TemporaryDirectory, Ec);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.CustomContentRoot = TemporaryDirectory.generic_string();
    REQUIRE(Vfs.Initialize(Config));

    REQUIRE(Vfs.WriteTextAtomic("engine://config/test_live.json", R"({"speed": 10})"));
    REQUIRE(Vfs.Exists("engine://config/test_live.json"));

    std::string ReadBack;
    REQUIRE(Vfs.ReadText("engine://config/test_live.json", ReadBack));
    REQUIRE(ReadBack == R"({"speed": 10})");

    const std::string PhysicalPath = Vfs.ResolveReadPath("engine://config/test_live.json");
    REQUIRE_FALSE(PhysicalPath.empty());

    plana::platform::FileWatcher Watcher;
    REQUIRE(Watcher.WatchFile("engine://config/test_live.json", PhysicalPath));
    REQUIRE(Watcher.PollChanges().empty());

    // Modify file atomically -> FileWatcher emits exactly one revision event.
    REQUIRE(Vfs.WriteTextAtomic("engine://config/test_live.json", R"({"speed": 25})"));
    const auto Events = Watcher.PollChanges(true);
    REQUIRE(Events.size() == 1);
    REQUIRE(Events[0].LogicalPath == "engine://config/test_live.json");
    REQUIRE(Events[0].Revision == 1);
    REQUIRE(Events[0].Content == R"({"speed": 25})");

    // Subsequent poll without change emits 0 events.
    REQUIRE(Watcher.PollChanges().empty());

    // Re-mounting an already-mounted root at a higher priority upgrades its precedence.
    const std::filesystem::path AltDirectory = TemporaryDirectory / "alt_override";
    std::filesystem::create_directories(AltDirectory / "config", Ec);
    REQUIRE(Vfs.MountDirectory("engine", AltDirectory.generic_string(), 10, true));
    REQUIRE(Vfs.WriteTextAtomic((AltDirectory / "config/test_live.json").generic_string(), R"({"speed": 999})"));
    REQUIRE(Vfs.ReadText("engine://config/test_live.json", ReadBack));
    REQUIRE(ReadBack == R"({"speed": 25})");
    REQUIRE(Vfs.MountDirectory("engine", AltDirectory.generic_string(), 200, true));
    REQUIRE(Vfs.ReadText("engine://config/test_live.json", ReadBack));
    REQUIRE(ReadBack == R"({"speed": 999})");

    // Sandbox escape attempts via drive roots or parent traversal must be rejected.
    REQUIRE(Vfs.ResolveReadPath("engine://C:/Windows/win.ini").empty());
    REQUIRE(Vfs.ResolveWritePath("engine://C:/Windows/win.ini").empty());
    REQUIRE(Vfs.ResolveReadPath("engine://../outside.json").empty());
    REQUIRE(Vfs.ResolveWritePath("engine://../outside.json").empty());
    // ':' never forms a logical path on any platform (Windows drives / NTFS alternate data streams).
    REQUIRE(Vfs.ResolveWritePath("engine://config/test_live.json:stream").empty());
    REQUIRE(Vfs.ResolveWritePath("/engine/C:/Windows/win.ini").empty());

    // UTF-8 non-ASCII (Korean) logical paths round-trip cleanly on Windows & Linux.
    const std::string Utf8Logical = "engine://scenes/한글_유니코드_테스트.json";
    REQUIRE(Vfs.WriteTextAtomic(Utf8Logical, R"({"utf8_ok": true})"));
    std::string Utf8Read;
    REQUIRE(Vfs.ReadText(Utf8Logical, Utf8Read));
    REQUIRE(Utf8Read == R"({"utf8_ok": true})");

    Vfs.Shutdown();
    std::filesystem::remove_all(TemporaryDirectory, Ec);
}

TEST_CASE("Test temp paths are unique per test process and keep their stem and extension", "[tests][tempdir]") {
    const std::filesystem::path PngPath = plana::test::MakeUniqueTemporaryPath("plana_temp_path_test", ".png");
    const std::filesystem::path DirectoryPath = plana::test::MakeUniqueTemporaryPath("plana_temp_path_test");

    REQUIRE(std::filesystem::equivalent(PngPath.parent_path(), std::filesystem::temp_directory_path()));
    REQUIRE(PngPath.extension() == ".png");
    REQUIRE(PngPath.stem() == DirectoryPath.filename());
    REQUIRE(DirectoryPath.filename().string() == "plana_temp_path_test_" + plana::test::GetProcessTemporaryToken());
    REQUIRE_FALSE(plana::test::GetProcessTemporaryToken().empty());
    REQUIRE(plana::test::MakeUniqueTemporaryPath("plana_temp_path_test") == DirectoryPath);
}
