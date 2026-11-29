#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/world/Components.h"

TEST_CASE("Uuid deterministic seed generation, name hashing, and string round-trip",
          "[core][uuid]") {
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

TEST_CASE("Reflection TypeDescriptor serializes, partial-patches, and builds JSON Schema",
          "[core][reflection]") {
    using plana::world::PrimitiveShape;
    using plana::world::ProceduralMeshComponent;
    using plana::world::TransformComponent;

    TransformComponent Trans{};
    Trans.Position = plana::core::WorldPos64{125000.5, -42.25, 987654.125};
    Trans.Scale = plana::core::Vec3{2.0f, 3.0f, 4.0f};

    const auto& TransDesc = TransformComponent::DescribeType();
    const nlohmann::json Serialized = TransDesc.SerializeToJson(&Trans);
    REQUIRE(Serialized["position"][0].get<double>() == Catch::Approx(125000.5).margin(1e-9));
    REQUIRE(Serialized["position"][2].get<double>() == Catch::Approx(987654.125).margin(1e-9));

    // Partial field patch preserves unmentioned fields (e.g. Scale).
    std::string Err;
    const nlohmann::json Patch = {
        {"position", {-10.0, 5.0, 20.0}},
    };
    REQUIRE(TransDesc.PatchFromJson(&Trans, Patch, Err));
    REQUIRE(Trans.Position.X == Catch::Approx(-10.0));
    REQUIRE(Trans.Position.Y == Catch::Approx(5.0));
    REQUIRE(Trans.Position.Z == Catch::Approx(20.0));
    REQUIRE(Trans.Scale == plana::core::Vec3{2.0f, 3.0f, 4.0f});

    // Reject unknown field names cleanly.
    const nlohmann::json InvalidPatch = {{"non_existent_field", 123}};
    REQUIRE_FALSE(TransDesc.PatchFromJson(&Trans, InvalidPatch, Err));
    REQUIRE_FALSE(Err.empty());

    // Enum reflection & JSON Schema generation.
    ProceduralMeshComponent Mesh{};
    const auto& MeshDesc = ProceduralMeshComponent::DescribeType();
    REQUIRE(MeshDesc.PatchFromJson(&Mesh, {{"shape", "Sphere"}, {"visible", false}}, Err));
    REQUIRE(Mesh.Shape == PrimitiveShape::Sphere);
    REQUIRE_FALSE(Mesh.Visible);

    const nlohmann::json Schema = MeshDesc.BuildJsonSchema();
    REQUIRE(Schema["type"] == "object");
    REQUIRE(Schema["properties"]["shape"]["enum"].size() == 3);
}

TEST_CASE("VirtualFileSystem logical mounts, atomic writes, and FileWatcher detection",
          "[platform][vfs][hotreload]") {
    const std::filesystem::path TempDir =
        std::filesystem::temp_directory_path() / "plana_m2_vfs_test";
    std::error_code Ec;
    std::filesystem::remove_all(TempDir, Ec);
    std::filesystem::create_directories(TempDir, Ec);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Cfg{};
    Cfg.CustomContentRoot = TempDir.generic_string();
    REQUIRE(Vfs.Initialize(Cfg));

    REQUIRE(Vfs.WriteTextAtomic("content://config/test_live.json", R"({"speed": 10})"));
    REQUIRE(Vfs.Exists("config/test_live.json"));

    std::string ReadBack;
    REQUIRE(Vfs.ReadText("config/test_live.json", ReadBack));
    REQUIRE(ReadBack == R"({"speed": 10})");

    const std::string PhysicalPath = Vfs.ResolveReadPath("config/test_live.json");
    REQUIRE_FALSE(PhysicalPath.empty());

    plana::platform::FileWatcher Watcher;
    REQUIRE(Watcher.WatchFile("config/test_live.json", PhysicalPath));
    REQUIRE(Watcher.PollChanges().empty());

    // Modify file atomically -> FileWatcher emits exactly one revision event.
    REQUIRE(Vfs.WriteTextAtomic("config/test_live.json", R"({"speed": 25})"));
    const auto Events = Watcher.PollChanges(true);
    REQUIRE(Events.size() == 1);
    REQUIRE(Events[0].LogicalPath == "config/test_live.json");
    REQUIRE(Events[0].Revision == 1);
    REQUIRE(Events[0].Content == R"({"speed": 25})");

    // Subsequent poll without change emits 0 events.
    REQUIRE(Watcher.PollChanges().empty());

    // Re-mounting an already-mounted root at a higher priority upgrades its precedence.
    const std::filesystem::path AltDir = TempDir / "alt_override";
    std::filesystem::create_directories(AltDir / "config", Ec);
    REQUIRE(Vfs.MountDirectory("content", AltDir.generic_string(), 10, true));
    REQUIRE(Vfs.WriteTextAtomic((AltDir / "config/test_live.json").generic_string(),
                                R"({"speed": 999})"));
    REQUIRE(Vfs.ReadText("config/test_live.json", ReadBack));
    REQUIRE(ReadBack == R"({"speed": 25})");
    REQUIRE(Vfs.MountDirectory("content", AltDir.generic_string(), 200, true));
    REQUIRE(Vfs.ReadText("config/test_live.json", ReadBack));
    REQUIRE(ReadBack == R"({"speed": 999})");

    Vfs.Shutdown();
    std::filesystem::remove_all(TempDir, Ec);
}
