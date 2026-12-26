#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "RuntimeWriteKey.h"
#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Matchers::ContainsSubstring;

constexpr std::string_view UnsetUuid = "00000000-0000-0000-0000-000000000000";

struct ComponentWorld {
    world::World World;

    ComponentWorld() {
        runtime::Runtime::RegisterEngineComponents(World);
    }
};

[[nodiscard]] world::EntityId SpawnFocusingCamera(world::World& Target, world::EntityId Focus) {
    const world::EntityId Camera = Target.Spawn("Camera");
    Target.AddOrReplace<world::TransformComponent>(Camera);
    Target.AddOrReplace<world::CameraComponent>(Camera);
    Target.AddOrReplace<world::DepthOfFieldComponent>(Camera).FocusTarget = Target.MakeRef(Focus);
    return Camera;
}

[[nodiscard]] const core::Json* FindEntry(const core::Json& Scene, const core::Uuid& Uuid) {
    for (const core::Json& Entry : Scene["Entities"].Elements()) {
        if (Entry.StringOr("Uuid") == Uuid.ToString()) {
            return &Entry;
        }
    }
    return nullptr;
}

}  // namespace

TEST_CASE("A scene save leaves out what the running game made and unsets links to it", "[world][scene]") {
    ComponentWorld Components;
    world::World& World = Components.World;
    const world::EntityId Authored = World.Spawn("Authored");
    World.AddOrReplace<world::TransformComponent>(Authored);
    const world::EntityId Made = World.SpawnAtRuntime(runtime::RuntimeWrite, "Made", core::Uuid::NewRandom());
    World.AddOrReplace<world::TransformComponent>(Made);
    CHECK(World.IsSpawnedAtRuntime(Made));
    CHECK_FALSE(World.IsSpawnedAtRuntime(Authored));

    const world::EntityId OnMade = SpawnFocusingCamera(World, Made);
    const world::EntityId OnAuthored = SpawnFocusingCamera(World, Authored);

    const core::Json Saved = world::SceneSerializer::ToJson(World);
    CHECK(FindEntry(Saved, World.GetUuid(Made)) == nullptr);
    REQUIRE(FindEntry(Saved, World.GetUuid(Authored)) != nullptr);
    const core::Json* MadeLink = FindEntry(Saved, World.GetUuid(OnMade));
    const core::Json* AuthoredLink = FindEntry(Saved, World.GetUuid(OnAuthored));
    REQUIRE(MadeLink != nullptr);
    REQUIRE(AuthoredLink != nullptr);
    CHECK((*MadeLink)["Components"]["DepthOfField"].StringOr("FocusTarget", UnsetUuid) == UnsetUuid);
    CHECK((*AuthoredLink)["Components"]["DepthOfField"].StringOr("FocusTarget") == "Authored");

    world::SceneEditSet Edits;
    Edits.RecordSpawn(World, Made);
    Edits.RecordName(World, Made);
    const std::vector<std::string> TransformFields = {"Position"};
    Edits.RecordFields(World, Made, "Transform", TransformFields);
    Edits.RecordComponentRemoved(World, Made, "Transform");
    Edits.RecordDestroyed(World, Made);
    CHECK(Edits.IsEmpty());
    const std::vector<std::string> FocusFields = {"FocusTarget"};
    Edits.RecordFields(World, OnMade, "DepthOfField", FocusFields);
    core::Json Scene = Saved;
    const std::vector<core::Uuid> Skipped = Edits.ApplyTo(Scene);
    CHECK(Skipped.empty());
    CHECK(
        (*FindEntry(Scene, World.GetUuid(OnMade)))["Components"]["DepthOfField"].StringOr("FocusTarget") == UnsetUuid
    );
}

TEST_CASE("Commands.SpawnPrefab marks every entity of the instance spawned at runtime", "[world][prefab][scene]") {
    const test::ScopedTemporaryDirectory Directory("plana_runtime_spawned_prefab");
    std::filesystem::create_directories(Directory.Path / "prefabs");
    const core::Json Prefab = {
        {"SchemaVersion", 5},
        {"Entities",
         {
             {{"Uuid", "11111111-1111-4111-8111-111111111111"},
              {"Name", "Ball"},
              {"Components", {{"Transform", core::Json::MakeObject()}}}},
             {{"Uuid", "22222222-2222-4222-8222-222222222222"},
              {"Name", "Glow"},
              {"Components",
               {{"Transform", core::Json::MakeObject()},
                {"ChildOf", {{"Parent", "11111111-1111-4111-8111-111111111111"}}}}}},
         }},
    };
    std::ofstream(Directory.Path / "prefabs" / "ball.prefab.json") << core::ToCompactJsonText(Prefab);
    platform::VirtualFileSystem Vfs;
    platform::VfsConfig Config{};
    Config.GameContentRoot = Directory.Path.string();
    Vfs.Initialize(Config);

    ComponentWorld Components;
    world::World& World = Components.World;
    World.GetPrefabs().SetFileSystem(&Vfs);
    const world::EntityRef Ball = World.GetCommands().SpawnPrefab(core::PrefabPath("game://prefabs/ball.prefab.json"));
    World.ApplyCommands();
    REQUIRE(World.Resolve(Ball).IsValid());
    CHECK(World.IsSpawnedAtRuntime(World.Resolve(Ball)));
    REQUIRE(World.FindEntityByName("Glow").IsValid());
    CHECK(World.IsSpawnedAtRuntime(World.FindEntityByName("Glow")));
    CHECK(world::SceneSerializer::ToJson(World)["Entities"].Size() == 0u);
}

TEST_CASE("A scene file holding a runtime-only component does not load", "[world][scene]") {
    ComponentWorld Components;
    const core::Json Scene = {
        {"SchemaVersion", world::SceneSerializer::CurrentSchemaVersion},
        {"Entities",
         {{{"Uuid", "11111111-1111-4111-8111-111111111111"},
           {"Name", "Made"},
           {"Components", {{"RuntimeSpawned", core::Json::MakeObject()}}}}}},
    };
    const core::Result<void> Loaded = world::SceneSerializer::FromJson(Components.World, Scene);
    REQUIRE_FALSE(Loaded);
    CHECK_THAT(Loaded.error().Message, ContainsSubstring("runtime-only component RuntimeSpawned"));
    CHECK_THAT(Loaded.error().Message, ContainsSubstring("migrate_scenes.py"));
}
