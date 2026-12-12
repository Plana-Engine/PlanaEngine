#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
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
    // Seeds and counters that mixed into one 64-bit state before (Seed ^ Counter * K) must still differ: the pair maps
    // to all 128 bits.
    constexpr plana::u64 CounterMultiplier = 0xD6E8FEB86659FD93ULL;
    const plana::u64 CollidingSeed = 0x1234ULL ^ (1ULL * CounterMultiplier) ^ (2ULL * CounterMultiplier);
    REQUIRE(Uuid::FromSeed(CollidingSeed, 2) != SeedA1);
    REQUIRE(Uuid::FromSeed(0x1235ULL, 1) != SeedA1);
    REQUIRE(Uuid::FromSeed(0x1234ULL, 1).High != Uuid::FromSeed(0x1234ULL, 1 + (1ULL << 32u)).High);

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
    using plana::world::MaterialOverrideComponent;
    using plana::world::ShadingModelOverride;
    using plana::world::TransformComponent;

    TransformComponent Transform{};
    Transform.Position = plana::core::WorldPosition64{125000.5, -42.25, 987654.125};
    Transform.Scale = plana::core::Vec3{2.0f, 3.0f, 4.0f};

    const auto& TransformDescription = TransformComponent::DescribeType();
    const plana::core::Json Serialized = TransformDescription.ToJson(&Transform);
    REQUIRE(Serialized["position"][0].AsF64().value_or(0.0) == Catch::Approx(125000.5).margin(1e-9));
    REQUIRE(Serialized["position"][2].AsF64().value_or(0.0) == Catch::Approx(987654.125).margin(1e-9));

    // Partial field patch preserves unmentioned fields (e.g. Scale).
    const plana::core::Json Patch = {
        {"position", {-10.0, 5.0, 20.0}},
    };
    REQUIRE(TransformDescription.PatchFromJson(&Transform, Patch));
    REQUIRE(Transform.Position.X == Catch::Approx(-10.0));
    REQUIRE(Transform.Position.Y == Catch::Approx(5.0));
    REQUIRE(Transform.Position.Z == Catch::Approx(20.0));
    REQUIRE(Transform.Scale == plana::core::Vec3{2.0f, 3.0f, 4.0f});

    // Reject unknown field names cleanly.
    const plana::core::Json InvalidPatch = {{"non_existent_field", 123}};
    CHECK(
        plana::test::FailureMessage(TransformDescription.PatchFromJson(&Transform, InvalidPatch)) ==
        "Transform: unknown field 'non_existent_field'"
    );

    // Enum reflection & JSON Schema generation.
    MaterialOverrideComponent Mesh{};
    const auto& MeshDescription = MaterialOverrideComponent::DescribeType();
    REQUIRE(MeshDescription
                .PatchFromJson(&Mesh, {{"shading_model", "Toon"}, {"material_asset_path", "engine://materials/m"}}));
    REQUIRE(Mesh.ShadingModel == ShadingModelOverride::Toon);
    REQUIRE(Mesh.MaterialAssetPath.GetPath() == "engine://materials/m");

    const plana::core::Json Schema = MeshDescription.BuildJsonSchema();
    REQUIRE(Schema["type"] == "object");
    REQUIRE(Schema["properties"]["shading_model"]["enum"].Size() == 4);

    // Transactional rollback: if any field in a multi-field patch fails validation (e.g. out-of-
    // range integer, unknown enum, or non-finite Vec4), earlier fields must NOT be mutated!
    Mesh.ShadingModel = ShadingModelOverride::FromMaterial;
    Mesh.TintColor = plana::core::Vec4{0.2f, 0.4f, 0.6f, 1.0f};
    Mesh.MaterialAssetPath = {};
    const plana::core::Json AtomicBadEnumPatch = {
        {"material_asset_path", "engine://materials/m"},
        {"shading_model", "InvalidNonExistentShading"},
    };
    REQUIRE_FALSE(MeshDescription.PatchFromJson(&Mesh, AtomicBadEnumPatch));
    REQUIRE_FALSE(Mesh.MaterialAssetPath.IsSet());
    REQUIRE(Mesh.ShadingModel == ShadingModelOverride::FromMaterial);

    const plana::core::Json AtomicOverflowVectorPatch = {
        {"material_asset_path", "engine://materials/m"},
        {"tint_color", {1.0e300, 1.0, 1.0, 1.0}},
    };
    REQUIRE_FALSE(MeshDescription.PatchFromJson(&Mesh, AtomicOverflowVectorPatch));
    REQUIRE_FALSE(Mesh.MaterialAssetPath.IsSet());
    REQUIRE(Mesh.TintColor == plana::core::Vec4{0.2f, 0.4f, 0.6f, 1.0f});

    // Strict integer range checks reject silent truncation/wraparound.
    CHECK(
        plana::test::FailureMessage(plana::core::FieldCodec<plana::i32>::FromJson(plana::core::Json(5000000000LL))) ==
        "integer out of 32-bit signed range"
    );
    CHECK(
        plana::test::FailureMessage(plana::core::FieldCodec<plana::u32>::FromJson(plana::core::Json(5000000000ULL))) ==
        "integer out of 32-bit unsigned range"
    );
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
    CHECK_FALSE(
        plana::world::TransformComponent::DescribeType().PatchFromJson(&Transform, {{"Scale", {1.0, 1.0, 1.0}}})
    );
    CHECK(plana::world::TransformComponent::DescribeType().PatchFromJson(&Transform, {{"scale", {1.0, 1.0, 1.0}}}));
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
    // EnumName views static, null-terminated text, so `.data()` is a valid C string for every value.
    for (const SampleEnumWithCount Value :
         {SampleEnumWithCount::First, SampleEnumWithCount::Count, static_cast<SampleEnumWithCount>(7)}) {
        const std::string_view Name = EnumName(Value);
        REQUIRE(Name.data() != nullptr);
        // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): this line tests that data() is null-terminated.
        CHECK(std::strlen(Name.data()) == Name.size());
    }
    CHECK(EnumFromName<SampleEnumWithCount>("First") == std::optional{SampleEnumWithCount::First});
    CHECK_FALSE(EnumFromName<SampleEnumWithCount>("Count").has_value());
    CHECK_FALSE(EnumFromName<SampleEnumWithCount>("first").has_value());

    // A reflected enum field lists every enumerator, reads back names and accepts only names.
    using plana::world::MaterialOverrideComponent;
    using plana::world::ShadingModelOverride;
    const plana::core::TypeDescriptor& Description = MaterialOverrideComponent::DescribeType();
    const plana::core::Json Schema = Description.BuildJsonSchema();
    std::vector<std::string> Names;
    for (const plana::core::Json& Name : Schema["properties"]["shading_model"]["enum"].Elements()) {
        if (const std::string* const Text = Name.AsString()) {
            Names.push_back(*Text);
        }
    }
    REQUIRE(Names.size() == EnumValues<ShadingModelOverride>.size());
    for (const ShadingModelOverride Value : EnumValues<ShadingModelOverride>) {
        CHECK(std::ranges::find(Names, std::string(EnumName(Value))) != Names.end());
    }

    MaterialOverrideComponent Mesh{};
    Mesh.ShadingModel = ShadingModelOverride::Unlit;
    CHECK(Description.ToJson(&Mesh)["shading_model"] == "Unlit");
    CHECK_FALSE(Description.PatchFromJson(&Mesh, {{"shading_model", 1}}));
    CHECK(Mesh.ShadingModel == ShadingModelOverride::Unlit);
}

TEST_CASE("VirtualFileSystem ListFiles optionally recurses into subdirectories", "[core][platform][vfs]") {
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

TEST_CASE(
    "VirtualFileSystem logical mounts, atomic writes, and FileWatcher detection",
    "[core][platform][vfs][hotreload]"
) {
    const std::filesystem::path TemporaryDirectory = plana::test::MakeUniqueTemporaryPath("plana_vfs_test");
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

TEST_CASE(
    "VirtualFileSystem refuses writes that name no mount instead of using the working directory",
    "[platform][vfs]"
) {
    const plana::test::ScopedTemporaryDirectory Content("plana_vfs_bare_write");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Content.Path.generic_string()}));

    const auto RequireRefused = [&Vfs](std::string_view Path, std::string_view Reason) {
        const plana::core::Result<void> Written = Vfs.WriteTextAtomic(Path, "{}");
        REQUIRE_FALSE(Written);
        CHECK(Written.error().Code == plana::core::ErrorCode::Refused);
        CHECK_THAT(Written.error().Message, Catch::Matchers::ContainsSubstring(std::string(Reason)));
    };
    // Bare relative paths, unmounted leading folders and content roots spelled without '://' never become
    // working-directory paths.
    RequireRefused("plana_bare_write_test.json", "names no mount");
    RequireRefused("plana_bare_write_test/config.json", "names no mount");
    RequireRefused("engine/plana_bare_write_test.json", "names no mount");
    CHECK_FALSE(std::filesystem::exists(std::filesystem::current_path() / "plana_bare_write_test.json"));
    CHECK_FALSE(std::filesystem::exists(std::filesystem::current_path() / "plana_bare_write_test"));
    CHECK(Vfs.ResolveWritePath("plana_bare_write_test.json").empty());
    // Reads that find nothing under a bare path fail the same way for every read call.
    std::vector<plana::u8> Bytes;
    CHECK_FALSE(Vfs.ReadBytes("plana_bare_write_test.json", Bytes));
    std::array<plana::u8, 4> Range{};
    plana::usize BytesRead = 0;
    CHECK_FALSE(Vfs.ReadRange("plana_bare_write_test.json", 0, Range.size(), Range, BytesRead));
    // An alias that is not mounted, or mounted read-only, has no writable location either.
    RequireRefused("nowhere://plana_bare_write_test.json", "no writable location");

    // The same file written through its mount lands in the content root.
    REQUIRE(Vfs.WriteTextAtomic("engine://plana_bare_write_test.json", "{}"));
    CHECK(std::filesystem::exists(Content.Path / "plana_bare_write_test.json"));
}

TEST_CASE("Test temp paths are unique per test process and keep their stem and extension", "[core][tests][tempdir]") {
    const std::filesystem::path PngPath = plana::test::MakeUniqueTemporaryPath("plana_temp_path_test", ".png");
    const std::filesystem::path DirectoryPath = plana::test::MakeUniqueTemporaryPath("plana_temp_path_test");

    REQUIRE(std::filesystem::equivalent(PngPath.parent_path(), std::filesystem::temp_directory_path()));
    REQUIRE(PngPath.extension() == ".png");
    REQUIRE(PngPath.stem() == DirectoryPath.filename());
    REQUIRE(DirectoryPath.filename().string() == "plana_temp_path_test_" + plana::test::GetProcessTemporaryToken());
    REQUIRE_FALSE(plana::test::GetProcessTemporaryToken().empty());
    REQUIRE(plana::test::MakeUniqueTemporaryPath("plana_temp_path_test") == DirectoryPath);
}

namespace {

struct RangeProbe {
    float RadiusM = 0.5f;
    float AngleDeg = 30.0f;
    plana::core::Vec3 HalfExtentsM{1.0f, 1.0f, 1.0f};
    plana::i32 Count = 2;
    float Free = 0.0f;
};

const plana::core::TypeDescriptor& DescribeRangeProbe() {
    static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<RangeProbe>("RangeProbe")
                                                              .Field("RadiusM", &RangeProbe::RadiusM)
                                                              .Range(0.05, 2.0)
                                                              .Step(0.01)
                                                              .Field("AngleDeg", &RangeProbe::AngleDeg)
                                                              .Range(0.0, 90.0)
                                                              .Field("HalfExtentsM", &RangeProbe::HalfExtentsM)
                                                              .AtLeast(0.0)
                                                              .Field("Count", &RangeProbe::Count)
                                                              .Range(1.0, 4.0)
                                                              .Field("Free", &RangeProbe::Free)
                                                              .Build();
    return Descriptor;
}

}  // namespace

TEST_CASE("Reflected field ranges reject out-of-range writes and appear in the schema", "[core][reflection]") {
    const plana::core::TypeDescriptor& Description = DescribeRangeProbe();
    RangeProbe Probe{};

    // In range: accepted, including the bounds themselves.
    REQUIRE(Description.PatchFromJson(&Probe, {{"radius_m", 2.0}, {"angle_deg", 0.0}, {"count", 4}}));
    CHECK(Probe.RadiusM == 2.0f);
    CHECK(Probe.Count == 4);

    // Out of range: rejected with the allowed range, and the patch leaves the instance unchanged.
    CHECK(
        plana::test::FailureMessage(Description.PatchFromJson(&Probe, {{"angle_deg", 45.0}, {"radius_m", -0.3}})) ==
        "RangeProbe.radius_m: value -0.3 is out of range: allowed range is 0.05 to 2"
    );
    CHECK(Probe.AngleDeg == 0.0f);
    CHECK(Probe.RadiusM == 2.0f);

    // Vector fields check every component; one-sided limits say so.
    CHECK(
        plana::test::FailureMessage(Description.PatchFromJson(&Probe, {{"half_extents_m", {1.0, -1.0, 1.0}}})) ==
        "RangeProbe.half_extents_m: value -1.0 is out of range: allowed values are 0 or more"
    );
    CHECK_FALSE(Description.PatchFromJson(&Probe, {{"count", 5}}));

    // A direct WriteJson (the DevTools Inspector path) gets the same check.
    const plana::core::FieldDescriptor* Angle = Description.FindField("angle_deg");
    REQUIRE(Angle != nullptr);
    CHECK_FALSE(Angle->WriteJson(&Probe, 120.0));
    CHECK(Angle->WriteJson(&Probe, 60.0));
    CHECK(Probe.AngleDeg == 60.0f);

    // Fields without a range accept anything their type accepts.
    CHECK(Description.PatchFromJson(&Probe, {{"free", -1.0e6}}));

    const plana::core::Json Schema = Description.BuildJsonSchema();
    CHECK(Schema["properties"]["radius_m"]["minimum"] == 0.05);
    CHECK(Schema["properties"]["radius_m"]["maximum"] == 2.0);
    CHECK(Schema["properties"]["radius_m"]["x_step"] == 0.01);
    CHECK(Schema["properties"]["half_extents_m"]["items"]["minimum"] == 0.0);
    CHECK_FALSE(Schema["properties"]["half_extents_m"]["items"].Contains("maximum"));
    CHECK_FALSE(Schema["properties"]["free"].Contains("minimum"));
    CHECK_FALSE(Schema["properties"]["free"].Contains("x_step"));
}

TEST_CASE("Engine fields with physical limits declare ranges", "[core][reflection]") {
    // A few fields agents often tune: the schema an agent reads carries the limits.
    const plana::core::Json Light = plana::world::SpotLightComponent::DescribeType().BuildJsonSchema();
    CHECK(Light["properties"]["outer_cone_deg"]["maximum"] == 90.0);
    CHECK(Light["properties"]["intensity_lm"]["minimum"] == 0.0);
    const plana::core::Json Projection = plana::world::ProjectionComponent::DescribeType().BuildJsonSchema();
    CHECK(Projection["properties"]["fov_y_deg"]["minimum"] == plana::world::CameraMinFovYDeg.Value);
    CHECK(Projection["properties"]["fov_y_deg"]["maximum"] == plana::world::CameraMaxFovYDeg.Value);

    plana::world::SpotLightComponent Spot{};
    const std::string Error = plana::test::FailureMessage(
        plana::world::SpotLightComponent::DescribeType().PatchFromJson(&Spot, {{"outer_cone_deg", 120.0}})
    );
    CHECK(Error.find("allowed range is 0 to 90") != std::string::npos);
}

namespace {

// A list of each element family: integers, vectors with a range, strings and Uuids (what EntityRef lists write).
struct ListProbe {
    std::vector<plana::u32> Counts;
    std::vector<plana::core::Vec3> PointsM;
    std::vector<std::string> Names;
    std::vector<plana::core::Uuid> Links;
};

const plana::core::TypeDescriptor& DescribeListProbe() {
    static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<ListProbe>("ListProbe")
                                                              .Field("Counts", &ListProbe::Counts)
                                                              .AtMost(10.0)
                                                              .Field("PointsM", &ListProbe::PointsM)
                                                              .AtLeast(0.0)
                                                              .Field("Names", &ListProbe::Names)
                                                              .Field("Links", &ListProbe::Links)
                                                              .Build();
    return Descriptor;
}

}  // namespace

TEST_CASE("List fields round-trip, reject a bad element whole, and describe their elements", "[core][reflection]") {
    using plana::core::FieldKind;
    using plana::core::Json;
    const plana::core::TypeDescriptor& Description = DescribeListProbe();
    const plana::core::Uuid Link = plana::core::Uuid::FromName("list-probe-link");

    ListProbe Probe{};
    Json Patch = Json::MakeObject();
    Patch["counts"] = Json::MakeArray({1, 2, 3});
    Patch["points_m"] = Json::MakeArray({Json::MakeArray({0.0, 1.0, 2.0}), Json::MakeArray({3.0, 4.0, 5.0})});
    Patch["names"] = Json::MakeArray({"door_a", "door_b"});
    Patch["links"] = Json::MakeArray({Link.ToString()});
    REQUIRE(Description.PatchFromJson(&Probe, Patch));
    CHECK(Probe.Counts == std::vector<plana::u32>{1u, 2u, 3u});
    REQUIRE(Probe.PointsM.size() == 2u);
    CHECK(Probe.PointsM[1] == plana::core::Vec3{3.0f, 4.0f, 5.0f});
    CHECK(Probe.Names == std::vector<std::string>{"door_a", "door_b"});
    REQUIRE(Probe.Links.size() == 1u);
    CHECK(Probe.Links[0] == Link);

    // Writing back gives the same JSON.
    Json Serialized = Description.ToJson(&Probe);
    CHECK(Serialized["counts"] == Patch["counts"]);
    CHECK(Serialized["names"] == Patch["names"]);
    CHECK(Serialized["links"] == Patch["links"]);

    // One bad element rejects the whole list and names its index; the field keeps its old value.
    const plana::core::FieldDescriptor* Names = Description.FindField("names");
    REQUIRE(Names != nullptr);
    CHECK(plana::test::FailureMessage(Names->WriteJson(&Probe, Json::MakeArray({"ok", 7}))).starts_with("element 1:"));
    CHECK(Probe.Names.size() == 2u);
    CHECK(
        plana::test::FailureMessage(Names->WriteJson(&Probe, Json(std::string("not a list")))) == "expected an array"
    );

    // Ranges apply to every number of every element, vectors included.
    CHECK_FALSE(Description.FindField("counts")->WriteJson(&Probe, Json::MakeArray({1, 11})));
    CHECK_FALSE(
        Description.FindField("points_m")->WriteJson(&Probe, Json::MakeArray({Json::MakeArray({0.0, -1.0, 0.0})}))
    );
    CHECK(Probe.PointsM.size() == 2u);

    // An empty list is a valid value.
    REQUIRE(Names->WriteJson(&Probe, Json::MakeArray()));
    CHECK(Probe.Names.empty());

    // The descriptor and schema say what each element is.
    CHECK(Names->Kind == FieldKind::Array);
    CHECK(Names->ElementKind == FieldKind::String);
    CHECK(Description.FindField("points_m")->ElementKind == FieldKind::Vector3);
    Json Schema = Description.BuildJsonSchema();
    CHECK(Schema["properties"]["names"]["type"] == "array");
    CHECK(Schema["properties"]["names"]["items"]["type"] == "string");
    CHECK(Schema["properties"]["links"]["items"]["format"] == "uuid");
    CHECK(Schema["properties"]["counts"]["items"]["maximum"] == 10.0);
    CHECK(Schema["properties"]["points_m"]["items"]["maxItems"] == 3);
    CHECK(Schema["properties"]["points_m"]["items"]["items"]["minimum"] == 0.0);
}

namespace {

struct NameProbe {
    plana::core::StringId Profile;
    std::vector<plana::core::StringId> Tags;
};

const plana::core::TypeDescriptor& DescribeNameProbe() {
    static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<NameProbe>("NameProbe")
                                                              .Field("Profile", &NameProbe::Profile)
                                                              .Field("Tags", &NameProbe::Tags)
                                                              .Build();
    return Descriptor;
}

}  // namespace

TEST_CASE("StringId fields read and write their text and describe themselves as strings", "[core][reflection]") {
    using plana::core::FieldKind;
    using plana::core::Json;
    using plana::core::StringId;
    const plana::core::TypeDescriptor& Description = DescribeNameProbe();

    NameProbe Probe{};
    Json Patch = Json::MakeObject();
    Patch["profile"] = "sprint";
    Patch["tags"] = Json::MakeArray({"door", "locked"});
    REQUIRE(Description.PatchFromJson(&Probe, Patch));
    CHECK(Probe.Profile == StringId::FromText("sprint"));
    CHECK(Probe.Tags == std::vector<StringId>{StringId::FromText("door"), StringId::FromText("locked")});

    Json Serialized = Description.ToJson(&Probe);
    CHECK(Serialized["profile"] == "sprint");
    CHECK(Serialized["tags"] == Patch["tags"]);

    // A name is text: anything else is refused and the field keeps its value.
    const plana::core::FieldDescriptor* Profile = Description.FindField("profile");
    REQUIRE(Profile != nullptr);
    CHECK(plana::test::FailureMessage(Profile->WriteJson(&Probe, Json(7))) == "expected string");
    CHECK(Probe.Profile == StringId::FromText("sprint"));

    CHECK(Profile->Kind == FieldKind::StringId);
    CHECK(Description.FindField("tags")->ElementKind == FieldKind::StringId);
    Json Schema = Description.BuildJsonSchema();
    CHECK(Schema["properties"]["profile"]["type"] == "string");
    CHECK(Schema["properties"]["tags"]["items"]["type"] == "string");
    CHECK_FALSE(Schema["properties"]["profile"].Contains("minimum"));
}
