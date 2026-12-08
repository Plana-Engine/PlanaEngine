#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

// Scenes hold only the root of each prefab instance; loading brings in the rest from the prefab file.

namespace {

using Catch::Matchers::ContainsSubstring;

constexpr const char* TurretUuid = "0a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d";
constexpr const char* BarrelUuid = "1b2c3d4e-5f6a-4b7c-9d8e-0f1a2b3c4d5e";
constexpr const char* FirstRootUuid = "2c3d4e5f-6a7b-4c8d-8e9f-1a2b3c4d5e6f";
constexpr const char* SecondRootUuid = "3d4e5f6a-7b8c-4d9e-9fa0-2b3c4d5e6f70";

[[nodiscard]] plana::core::Uuid ParseUuid(const std::string& Text) {
    plana::core::Uuid Parsed{};
    REQUIRE(plana::core::Uuid::TryParse(Text, Parsed));
    return Parsed;
}

// A turret: a root with a box mesh and a barrel above it.
[[nodiscard]] plana::core::Json MakeTurretPrefab() {
    return {
        {"schema_version", 5},
        {"entities",
         {{{"uuid", TurretUuid},
           {"name", "Turret"},
           {"components",
            {{"Transform", {{"position", {0.0, 5.0, 0.0}}}},
             {"StaticMesh", {{"mesh_asset_path", "engine://primitives/box"}}}}}},
          {{"uuid", BarrelUuid},
           {"name", "Barrel"},
           {"components", {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", TurretUuid}}}}}}}},
    };
}

[[nodiscard]] plana::core::Json MakeInstanceEntry(const char* Uuid, const char* Name, double X) {
    return {
        {"uuid", Uuid},
        {"name", Name},
        {"components",
         {{"Transform", {{"position", {X, 0.0, 0.0}}}}, {"Prefab", {{"path", "game://prefabs/turret.prefab.json"}}}}},
    };
}

// Entities is a list: a braced single entry would otherwise turn into that entry itself, not an array of it.
[[nodiscard]] plana::core::Json MakeScene(std::initializer_list<plana::core::Json> Entities) {
    return {
        {"schema_version", 5},
        {"scene_name", "Yard"},
        {"entities", plana::core::Json(std::vector<plana::core::Json>(Entities))}
    };
}

struct TurretContent {
    plana::test::ScopedTemporaryDirectory Directory{"prefab_scene"};
    plana::platform::VirtualFileSystem Vfs;
    plana::world::World Target;

    TurretContent() {
        std::filesystem::create_directories(Directory.Path / "prefabs");
        std::ofstream(Directory.Path / "prefabs" / "turret.prefab.json")
            << plana::core::ToCompactJsonText(MakeTurretPrefab());
        plana::platform::VfsConfig Config{};
        Config.GameContentRoot = Directory.Path.string();
        REQUIRE(Vfs.Initialize(Config));
        plana::runtime::Runtime::RegisterEngineComponents(Target);
        Target.GetPrefabs().SetFileSystem(&Vfs);
    }

    [[nodiscard]] plana::world::EntityId Barrel(const char* RootUuid) {
        std::string Error;
        const auto Template =
            Target.GetPrefabs().Get(Target, plana::world::PrefabPath("game://prefabs/turret.prefab.json"), Error);
        REQUIRE(Template != nullptr);
        return Target.FindEntityByUuid(
            plana::world::MakePrefabInstanceUuid(ParseUuid(RootUuid), *Template, ParseUuid(BarrelUuid))
        );
    }
};

}  // namespace

TEST_CASE("Prefab scenes: loading brings in each instance, saving writes only its root", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    std::string Error;
    const plana::core::Json Scene = MakeScene({MakeInstanceEntry(FirstRootUuid, "TurretA", 3.0)});
    REQUIRE(plana::world::SceneSerializer::LoadFromJson(World, Scene, Error));
    CHECK(World.GetAliveEntityCount() == 2u);

    const plana::world::EntityId Root = World.FindEntityByUuid(ParseUuid(FirstRootUuid));
    REQUIRE(Root.IsValid());
    // The root keeps the scene's name and placement and takes the rest from the prefab.
    CHECK(World.TryGet<plana::world::NameComponent>(Root)->Name == "TurretA");
    CHECK(World.TryGet<plana::world::TransformComponent>(Root)->Position.X == 3.0);
    CHECK(World.TryGet<plana::world::TransformComponent>(Root)->Position.Y == 0.0);
    REQUIRE(World.TryGet<plana::world::StaticMeshComponent>(Root) != nullptr);
    const plana::world::EntityId Barrel = Content.Barrel(FirstRootUuid);
    REQUIRE(Barrel.IsValid());
    CHECK(World.TryGet<plana::world::ChildOfComponent>(Barrel)->Parent.Id == ParseUuid(FirstRootUuid));

    const plana::core::Json Saved = plana::world::SceneSerializer::SaveToJson(World);
    REQUIRE(Saved["entities"].Size() == 1u);
    const plana::core::Json& Components = Saved["entities"][0]["components"];
    CHECK(Components.Contains("Prefab"));
    CHECK(Components.Contains("Transform"));
    CHECK_FALSE(Components.Contains("StaticMesh"));
    // The saved scene loads back into the same instance.
    REQUIRE(plana::world::SceneSerializer::LoadFromJson(World, Saved, Error));
    CHECK(World.GetAliveEntityCount() == 2u);
    CHECK(Content.Barrel(FirstRootUuid).IsValid());
}

TEST_CASE("Prefab scenes: a scene that cannot bring in an instance does not load", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    std::string Error;
    REQUIRE(World.SpawnWithUuid("Keeper", ParseUuid(SecondRootUuid)).IsValid());

    SECTION("an instance root with its own component values") {
        plana::core::Json Entry = MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0);
        Entry["components"]["StaticMesh"] = {{"visible", false}};
        CHECK_FALSE(plana::world::SceneSerializer::LoadFromJson(World, MakeScene({Entry}), Error));
        CHECK_THAT(Error, ContainsSubstring("instance overrides are not supported"));
    }
    SECTION("a missing prefab") {
        plana::core::Json Entry = MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0);
        Entry["components"]["Prefab"]["path"] = "game://prefabs/missing.prefab.json";
        CHECK_FALSE(plana::world::SceneSerializer::LoadFromJson(World, MakeScene({Entry}), Error));
        CHECK_THAT(Error, ContainsSubstring("missing.prefab.json"));
    }
    // The world is left as it was.
    CHECK(World.GetAliveEntityCount() == 1u);
    CHECK(World.FindEntityByName("Keeper").IsValid());
}

TEST_CASE("Prefab scenes: scene hot reload adds and removes whole instances", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    std::string Error;
    const plana::core::Json First = MakeScene({MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0)});
    REQUIRE(plana::world::SceneSerializer::LoadFromJson(World, First, Error));

    // A second instance appears; the first one's barrel stays although the file does not list it.
    const plana::core::Json Second = MakeScene(
        {MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0), MakeInstanceEntry(SecondRootUuid, "TurretB", 6.0)}
    );
    const plana::core::Json PreviousFirst = First;
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, Second, Error, &PreviousFirst));
    CHECK(World.GetAliveEntityCount() == 4u);
    CHECK(Content.Barrel(FirstRootUuid).IsValid());
    CHECK(Content.Barrel(SecondRootUuid).IsValid());
    REQUIRE(World.TryGet<plana::world::StaticMeshComponent>(World.FindEntityByName("TurretA")) != nullptr);

    // Removing a root from the file removes its whole instance.
    const plana::core::Json Third = MakeScene({MakeInstanceEntry(SecondRootUuid, "TurretB", 6.0)});
    const plana::core::Json PreviousSecond = Second;
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, Third, Error, &PreviousSecond));
    CHECK(World.GetAliveEntityCount() == 2u);
    CHECK_FALSE(Content.Barrel(FirstRootUuid).IsValid());
}
