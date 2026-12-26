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
#include "TestValueOf.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"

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

    REQUIRE(Uuid::Parse(Formatted) == SeedA1);

    const Uuid Named1 = Uuid::FromName("scenes/default_sandbox.scene.json");
    const Uuid Named2 = Uuid::FromName("scenes/default_sandbox.scene.json");
    const Uuid NamedOther = Uuid::FromName("scenes/other.scene.json");
    REQUIRE(Named1 == Named2);
    REQUIRE(Named1 != NamedOther);

    REQUIRE_FALSE(Uuid::Parse("not-a-valid-uuid").has_value());
}

TEST_CASE("Reflection TypeDescriptor serializes, partial-patches, and builds JSON Schema", "[core][reflection]") {
    using plana::world::MaterialOverrideComponent;
    using plana::world::ShadingModelOverride;
    using plana::world::TransformComponent;

    TransformComponent Transform{};
    Transform.Position = plana::core::WorldPosition64{125000.5, -42.25, 987654.125};
    Transform.Scale = plana::core::Vec3{2.0f, 3.0f, 4.0f};

    const auto& TransformDescription = TransformComponent::DescribeType();
    const plana::core::Json Serialized = TransformDescription.ToJson(&Transform, plana::core::FieldFilter::Saved);
    REQUIRE(plana::test::ValueOf(Serialized["position"][0].AsF64()) == Catch::Approx(125000.5).margin(1e-9));
    REQUIRE(plana::test::ValueOf(Serialized["position"][2].AsF64()) == Catch::Approx(987654.125).margin(1e-9));

    const plana::core::Json Patch = {
        {"position", {-10.0, 5.0, 20.0}},
    };
    REQUIRE(TransformDescription.PatchFromJson(&Transform, Patch, plana::core::FieldFilter::All));
    REQUIRE(Transform.Position.X == Catch::Approx(-10.0));
    REQUIRE(Transform.Position.Y == Catch::Approx(5.0));
    REQUIRE(Transform.Position.Z == Catch::Approx(20.0));
    REQUIRE(Transform.Scale == plana::core::Vec3{2.0f, 3.0f, 4.0f});

    const plana::core::Json InvalidPatch = {{"non_existent_field", 123}};
    CHECK(
        plana::test::FailureMessage(
            TransformDescription.PatchFromJson(&Transform, InvalidPatch, plana::core::FieldFilter::All)
        ) == "Transform: unknown field 'non_existent_field' (known: position, rotation, scale, teleport_serial)"
    );

    MaterialOverrideComponent Mesh{};
    const auto& MeshDescription = MaterialOverrideComponent::DescribeType();
    REQUIRE(MeshDescription.PatchFromJson(
        &Mesh,
        {{"shading_model", "Toon"}, {"material_asset_path", "engine://materials/m"}},
        plana::core::FieldFilter::All
    ));
    REQUIRE(Mesh.ShadingModel == ShadingModelOverride::Toon);
    REQUIRE(Mesh.MaterialAssetPath.GetPath() == "engine://materials/m");

    const plana::core::Json Schema = MeshDescription.BuildJsonSchema();
    REQUIRE(Schema["type"] == "object");
    REQUIRE(Schema["properties"]["shading_model"]["enum"].Size() == 4);

    Mesh.ShadingModel = ShadingModelOverride::FromMaterial;
    Mesh.TintColor = plana::core::Vec4{0.2f, 0.4f, 0.6f, 1.0f};
    Mesh.MaterialAssetPath = {};
    const plana::core::Json AtomicBadEnumPatch = {
        {"material_asset_path", "engine://materials/m"},
        {"shading_model", "InvalidNonExistentShading"},
    };
    REQUIRE_FALSE(MeshDescription.PatchFromJson(&Mesh, AtomicBadEnumPatch, plana::core::FieldFilter::All));
    REQUIRE_FALSE(Mesh.MaterialAssetPath.IsSet());
    REQUIRE(Mesh.ShadingModel == ShadingModelOverride::FromMaterial);

    const plana::core::Json AtomicOverflowVectorPatch = {
        {"material_asset_path", "engine://materials/m"},
        {"tint_color", {1.0e300, 1.0, 1.0, 1.0}},
    };
    REQUIRE_FALSE(MeshDescription.PatchFromJson(&Mesh, AtomicOverflowVectorPatch, plana::core::FieldFilter::All));
    REQUIRE_FALSE(Mesh.MaterialAssetPath.IsSet());
    REQUIRE(Mesh.TintColor == plana::core::Vec4{0.2f, 0.4f, 0.6f, 1.0f});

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

    plana::world::TransformComponent Transform{};
    CHECK_FALSE(
        plana::world::TransformComponent::DescribeType()
            .PatchFromJson(&Transform, {{"Scale", {1.0, 1.0, 1.0}}}, plana::core::FieldFilter::All)
    );
    CHECK(
        plana::world::TransformComponent::DescribeType()
            .PatchFromJson(&Transform, {{"scale", {1.0, 1.0, 1.0}}}, plana::core::FieldFilter::All)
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
    CHECK(Description.ToJson(&Mesh, plana::core::FieldFilter::Saved)["shading_model"] == "Unlit");
    CHECK_FALSE(Description.PatchFromJson(&Mesh, {{"shading_model", 1}}, plana::core::FieldFilter::All));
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
    Vfs.Initialize(Config);

    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/source_b/asset/b.scene.json", "{}"));
    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/source_a/a.scene.json", "{}"));
    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/top.scene.json", "{}"));
    REQUIRE(Vfs.WriteTextAtomic("engine://vfs_list_test/source_a/readme.txt", "x"));
    REQUIRE(std::filesystem::exists(TemporaryDirectory / "vfs_list_test" / "top.scene.json"));

    const std::vector<std::string> Flat = Vfs.ListFiles("engine://vfs_list_test", ".scene.json");
    REQUIRE(Flat == std::vector<std::string>{"engine://vfs_list_test/top.scene.json"});
    const plana::core::Result<std::string> FlatTextRead = Vfs.ReadText(Flat.front());
    REQUIRE(FlatTextRead);
    const std::string& FlatText = *FlatTextRead;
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

    REQUIRE(Vfs.ListFiles("vfs_list_test", ".scene.json").empty());
    REQUIRE_FALSE(Vfs.FindMountedLooseFile("vfs_list_test/top.scene.json").has_value());
    REQUIRE_FALSE(Vfs.FindMountedLooseFile("engine/vfs_list_test/top.scene.json").has_value());
    REQUIRE_FALSE(Vfs.FindMountedLooseFile("/engine/vfs_list_test/top.scene.json").has_value());
    REQUIRE(Vfs.ResolveMountedWritePath("vfs_list_test/new.scene.json").empty());
    REQUIRE(Vfs.FindMountedLooseFile("engine://vfs_list_test/top.scene.json").has_value());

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
    Vfs.Initialize(Config);

    REQUIRE(Vfs.WriteTextAtomic("engine://tuning/test_live.json", R"({"speed": 10})"));
    REQUIRE(Vfs.Exists("engine://tuning/test_live.json"));

    const plana::core::Result<std::string> LiveRead = Vfs.ReadText("engine://tuning/test_live.json");
    REQUIRE(LiveRead);
    const std::string& ReadBack = *LiveRead;
    REQUIRE(ReadBack == R"({"speed": 10})");

    const std::string PhysicalPath = plana::test::ValueOf(Vfs.FindLooseFile("engine://tuning/test_live.json"));

    plana::platform::FileWatcher Watcher;
    REQUIRE(Watcher.WatchFile("engine://tuning/test_live.json", PhysicalPath));
    REQUIRE(Watcher.PollChanges().empty());

    REQUIRE(Vfs.WriteTextAtomic("engine://tuning/test_live.json", R"({"speed": 25})"));
    const auto Events = Watcher.PollChanges(true);
    REQUIRE(Events.size() == 1);
    REQUIRE(Events[0].LogicalPath == "engine://tuning/test_live.json");
    REQUIRE(Events[0].Revision == 1);
    REQUIRE(Events[0].Content == R"({"speed": 25})");

    REQUIRE(Watcher.PollChanges().empty());

    const std::filesystem::path AltDirectory = TemporaryDirectory / "alt_override";
    std::filesystem::create_directories(AltDirectory / "tuning", Ec);
    Vfs.MountDirectory("engine", AltDirectory.generic_string(), 10, true);
    REQUIRE(Vfs.WriteTextAtomic((AltDirectory / "tuning/test_live.json").generic_string(), R"({"speed": 999})"));
    REQUIRE(plana::test::ValueOf(Vfs.ReadText("engine://tuning/test_live.json")) == R"({"speed": 25})");
    Vfs.MountDirectory("engine", AltDirectory.generic_string(), 200, true);
    REQUIRE(plana::test::ValueOf(Vfs.ReadText("engine://tuning/test_live.json")) == R"({"speed": 999})");

    REQUIRE_FALSE(Vfs.FindLooseFile("engine://C:/Windows/win.ini").has_value());
    REQUIRE(Vfs.ResolveWritePath("engine://C:/Windows/win.ini").empty());
    REQUIRE_FALSE(Vfs.FindLooseFile("engine://../outside.json").has_value());
    REQUIRE(Vfs.ResolveWritePath("engine://../outside.json").empty());
    // ':' never forms a logical path on any platform (Windows drives / NTFS alternate data streams).
    REQUIRE(Vfs.ResolveWritePath("engine://tuning/test_live.json:stream").empty());
    REQUIRE(Vfs.ResolveWritePath("/engine/C:/Windows/win.ini").empty());

    // UTF-8 non-ASCII (Korean) logical paths round-trip cleanly on Windows & Linux.
    const std::string Utf8Logical = "engine://scenes/한글_유니코드_테스트.json";
    REQUIRE(Vfs.WriteTextAtomic(Utf8Logical, R"({"utf8_ok": true})"));
    const plana::core::Result<std::string> Utf8Text = Vfs.ReadText(Utf8Logical);
    REQUIRE(Utf8Text);
    const std::string& Utf8Read = *Utf8Text;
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
    Vfs.Initialize({.CustomContentRoot = Content.Path.generic_string()});

    const auto RequireRefused = [&Vfs](std::string_view Path, std::string_view Reason) {
        const plana::core::Result<void> Written = Vfs.WriteTextAtomic(Path, "{}");
        REQUIRE_FALSE(Written);
        CHECK(Written.error().Code == plana::core::ErrorCode::Refused);
        CHECK_THAT(Written.error().Message, Catch::Matchers::ContainsSubstring(std::string(Reason)));
    };
    RequireRefused("plana_bare_write_test.json", "names no mount");
    RequireRefused("plana_bare_write_test/config.json", "names no mount");
    RequireRefused("engine/plana_bare_write_test.json", "names no mount");
    CHECK_FALSE(std::filesystem::exists(std::filesystem::current_path() / "plana_bare_write_test.json"));
    CHECK_FALSE(std::filesystem::exists(std::filesystem::current_path() / "plana_bare_write_test"));
    CHECK(Vfs.ResolveWritePath("plana_bare_write_test.json").empty());
    CHECK_FALSE(Vfs.ReadBytes("plana_bare_write_test.json"));
    std::array<plana::u8, 4> Range{};
    CHECK_FALSE(Vfs.ReadRange("plana_bare_write_test.json", 0, Range.size(), Range));
    RequireRefused("nowhere://plana_bare_write_test.json", "no writable location");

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
    static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<RangeProbe>()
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

    REQUIRE(Description.PatchFromJson(
        &Probe,
        {{"radius_m", 2.0}, {"angle_deg", 0.0}, {"count", 4}},
        plana::core::FieldFilter::All
    ));
    CHECK(Probe.RadiusM == 2.0f);
    CHECK(Probe.Count == 4);

    CHECK(
        plana::test::FailureMessage(
            Description.PatchFromJson(&Probe, {{"angle_deg", 45.0}, {"radius_m", -0.3}}, plana::core::FieldFilter::All)
        ) == "RangeProbe.radius_m: value -0.3 is out of range: allowed range is 0.05 to 2"
    );
    CHECK(Probe.AngleDeg == 0.0f);
    CHECK(Probe.RadiusM == 2.0f);

    CHECK(
        plana::test::FailureMessage(
            Description.PatchFromJson(&Probe, {{"half_extents_m", {1.0, -1.0, 1.0}}}, plana::core::FieldFilter::All)
        ) == "RangeProbe.half_extents_m: value -1.0 is out of range: allowed values are 0 or more"
    );
    CHECK_FALSE(Description.PatchFromJson(&Probe, {{"count", 5}}, plana::core::FieldFilter::All));

    const plana::core::FieldDescriptor* Angle = Description.FindField("angle_deg");
    REQUIRE(Angle != nullptr);
    CHECK_FALSE(Angle->WriteJson(&Probe, 120.0));
    CHECK(Angle->WriteJson(&Probe, 60.0));
    CHECK(Probe.AngleDeg == 60.0f);

    CHECK(Description.PatchFromJson(&Probe, {{"free", -1.0e6}}, plana::core::FieldFilter::All));

    const plana::core::Json Schema = Description.BuildJsonSchema();
    CHECK(Schema["properties"]["radius_m"]["minimum"] == 0.05);
    CHECK(Schema["properties"]["radius_m"]["maximum"] == 2.0);
    CHECK(Schema["properties"]["radius_m"]["x_step"] == 0.01);
    CHECK(Schema["properties"]["half_extents_m"]["items"]["minimum"] == 0.0);
    CHECK_FALSE(Schema["properties"]["half_extents_m"]["items"].Contains("maximum"));
    CHECK_FALSE(Schema["properties"]["free"].Contains("minimum"));
    CHECK_FALSE(Schema["properties"]["free"].Contains("x_step"));
}

TEST_CASE("The schema says which fields are linear colors", "[core][reflection]") {
    const plana::core::Json Light = plana::world::PointLightComponent::DescribeType().BuildJsonSchema();
    CHECK(Light["properties"]["color"]["x_linear_color"] == true);
    CHECK_FALSE(Light["properties"]["range_m"].Contains("x_linear_color"));
}

TEST_CASE("Engine fields with physical limits declare ranges", "[core][reflection]") {
    const plana::core::Json Light = plana::world::SpotLightComponent::DescribeType().BuildJsonSchema();
    CHECK(Light["properties"]["outer_cone_deg"]["maximum"] == 90.0);
    CHECK(Light["properties"]["intensity_lm"]["minimum"] == 0.0);
    const plana::core::Json Projection = plana::world::ProjectionComponent::DescribeType().BuildJsonSchema();
    CHECK(Projection["properties"]["fov_y_deg"]["minimum"] == plana::world::CameraMinFovYDeg.Value);
    CHECK(Projection["properties"]["fov_y_deg"]["maximum"] == plana::world::CameraMaxFovYDeg.Value);

    plana::world::SpotLightComponent Spot{};
    const std::string Error = plana::test::FailureMessage(
        plana::world::SpotLightComponent::DescribeType()
            .PatchFromJson(&Spot, {{"outer_cone_deg", 120.0}}, plana::core::FieldFilter::All)
    );
    CHECK(Error.find("allowed range is 0 to 90") != std::string::npos);
}

namespace {

struct ListProbe {
    std::vector<plana::u32> Counts;
    std::vector<plana::core::Vec3> PointsM;
    std::vector<std::string> Names;
    std::vector<plana::world::EntityRef> Links;
};

const plana::core::TypeDescriptor& DescribeListProbe() {
    static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<ListProbe>()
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
    REQUIRE(Description.PatchFromJson(&Probe, Patch, plana::core::FieldFilter::All));
    CHECK(Probe.Counts == std::vector<plana::u32>{1u, 2u, 3u});
    REQUIRE(Probe.PointsM.size() == 2u);
    CHECK(Probe.PointsM[1] == plana::core::Vec3{3.0f, 4.0f, 5.0f});
    CHECK(Probe.Names == std::vector<std::string>{"door_a", "door_b"});
    REQUIRE(Probe.Links.size() == 1u);
    CHECK(Probe.Links[0].Id == Link);

    Json Serialized = Description.ToJson(&Probe, plana::core::FieldFilter::Saved);
    CHECK(Serialized["counts"] == Patch["counts"]);
    CHECK(Serialized["names"] == Patch["names"]);
    CHECK(Serialized["links"] == Patch["links"]);

    const plana::core::FieldDescriptor* Names = Description.FindField("names");
    REQUIRE(Names != nullptr);
    CHECK(plana::test::FailureMessage(Names->WriteJson(&Probe, Json::MakeArray({"ok", 7}))).starts_with("element 1:"));
    CHECK(Probe.Names.size() == 2u);
    CHECK(
        plana::test::FailureMessage(Names->WriteJson(&Probe, Json(std::string("not a list")))) == "expected an array"
    );

    CHECK_FALSE(Description.FindField("counts")->WriteJson(&Probe, Json::MakeArray({1, 11})));
    CHECK_FALSE(
        Description.FindField("points_m")->WriteJson(&Probe, Json::MakeArray({Json::MakeArray({0.0, -1.0, 0.0})}))
    );
    CHECK(Probe.PointsM.size() == 2u);

    REQUIRE(Names->WriteJson(&Probe, Json::MakeArray()));
    CHECK(Probe.Names.empty());

    CHECK(Names->Kind == FieldKind::Array);
    CHECK(Names->ElementKind == FieldKind::String);
    CHECK(Description.FindField("points_m")->ElementKind == FieldKind::Vector3);
    Json Schema = Description.BuildJsonSchema();
    CHECK(Schema["properties"]["names"]["type"] == "array");
    CHECK(Schema["properties"]["names"]["items"]["type"] == "string");
    CHECK(Schema["properties"]["links"]["items"]["format"] == "entity name or uuid");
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
    static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<NameProbe>()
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
    REQUIRE(Description.PatchFromJson(&Probe, Patch, plana::core::FieldFilter::All));
    CHECK(Probe.Profile == StringId::FromText("sprint"));
    CHECK(Probe.Tags == std::vector<StringId>{StringId::FromText("door"), StringId::FromText("locked")});

    Json Serialized = Description.ToJson(&Probe, plana::core::FieldFilter::Saved);
    CHECK(Serialized["profile"] == "sprint");
    CHECK(Serialized["tags"] == Patch["tags"]);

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
