// What an edit leaves behind always opens again: Stop, a save and the next start of the Editor.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "PrefabYard.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Yard = test::PrefabYard;

void CheckStops(Yard& Game) {
    const core::Result<core::Json> Stopped = Game.Try("sim_stop", core::Json::MakeObject());
    INFO(test::WhyFailed(Stopped));
    CHECK(Stopped.has_value());
}

// A save may refuse, but what is on disk after it has to open.
void CheckOpensAfterSave(Yard& Game) {
    Game.Attempt("scene_save");
    const core::Result<void> Opened = Game.Reopen();
    INFO("reopen: " << test::WhyFailed(Opened));
    REQUIRE(Opened.has_value());
    CHECK(Game.Find(Yard::PostUuid).IsValid());
}

[[nodiscard]] bool CastsShadows(const Yard& Game, std::string_view Uuid) {
    return Game.GetWorld().Get<world::MeshComponent>(Game.Find(Uuid)).CastShadows;
}

}  // namespace

TEST_CASE("A new prefab instance with a changed root value survives Stop and a save", "[agent][prefab][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    std::string Placed;
    SECTION("placed") {
        Placed = Game.Make("prefab_spawn", {{"prefab", Yard::LampPath}, {"name", "Placed"}});
    }
    SECTION("duplicated") {
        Placed = Game.Make("entity_duplicate", {{"uuid", Yard::FirstLampUuid}});
    }
    Game.Do("entity_patch", {{"uuid", Placed}, {"components", {{"Mesh", {{"cast_shadows", false}}}}}});
    Game.Play();

    CheckStops(Game);
    CHECK_FALSE(Game.GetEngine().HasPlayStarted());
    REQUIRE(Game.Find(Placed).IsValid());
    CHECK_FALSE(CastsShadows(Game, Placed));
    CheckOpensAfterSave(Game);
    CHECK(Game.Find(Placed).IsValid());
}

TEST_CASE("No value of a Prefab component makes the scene unreadable", "[agent][prefab][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    const auto SetPath = [&Game](std::string_view Uuid, std::string_view Path) {
        Game.Attempt("entity_patch", {{"uuid", Uuid}, {"components", {{"Prefab", {{"path", Path}}}}}});
    };
    SECTION("added to a plain entity") {
        SetPath(Yard::PostUuid, "");
    }
    SECTION("emptied on an instance") {
        SetPath(Yard::FirstLampUuid, "");
    }
    SECTION("a file that does not exist") {
        SetPath(Yard::FirstLampUuid, "game://prefabs/missing.prefab.json");
    }
    SECTION("the same, with Play and Stop before the save") {
        SetPath(Yard::FirstLampUuid, "game://prefabs/missing.prefab.json");
        Game.Play();
        CheckStops(Game);
    }
    CheckOpensAfterSave(Game);
}

TEST_CASE(
    "A prefab changed so a placed child instance cannot hold it leaves the scene readable",
    "[agent][prefab][reopen]"
) {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do(
        "entity_patch",
        {{"uuid", Yard::SecondLampUuid}, {"components", {{"ChildOf", {{"parent", Yard::PostUuid}}}}}}
    );
    Game.Do("scene_save");
    REQUIRE(Game.Reopen());

    // A RigidBody works only on an entity without a parent; the first lamp has none, the second one has.
    Game.Attempt(
        "entity_patch",
        {{"uuid", Yard::FirstLampUuid},
         {"components", {{"Collider", core::Json::MakeObject()}, {"RigidBody", core::Json::MakeObject()}}}}
    );
    CheckOpensAfterSave(Game);
    CHECK(Game.Find(Yard::SecondLampUuid).IsValid());
}

TEST_CASE("Taking the Prefab component off an instance keeps its model and parts", "[agent][prefab][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Attempt("entity_patch", {{"uuid", Yard::FirstLampUuid}, {"remove_components", {"Prefab"}}});
    SECTION("saved and opened again") {
        CheckOpensAfterSave(Game);
    }
    SECTION("Play and Stop") {
        Game.Play();
        CheckStops(Game);
    }
    REQUIRE(Game.Find(Yard::FirstLampUuid).IsValid());
    CHECK(Game.GetWorld().TryGet<world::MeshComponent>(Game.Find(Yard::FirstLampUuid)) != nullptr);
    CHECK(Game.CountBulbs(Yard::FirstLampUuid) == 1u);
}

TEST_CASE("Duplicating an instance the game spawned survives Stop and a save", "[agent][prefab][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Play();
    Game.GetEngine().GetWorld().GetCommands().SpawnPrefab(
        core::PrefabPath(Yard::LampPath),
        world::PrefabSpawnOptions{.Name = "Spawned"}
    );
    Game.GetEngine().StepFrames(2);
    const world::EntityId Spawned = Game.GetWorld().FindEntityByName("Spawned");
    REQUIRE(Spawned.IsValid());
    REQUIRE(Game.GetWorld().IsSpawnedAtRuntime(Spawned));
    Game.GetEngine().SetSimulationPaused(true);
    const std::string Copy = Game.Make("entity_duplicate", {{"uuid", Game.GetWorld().GetUuid(Spawned).ToString()}});

    CheckStops(Game);
    REQUIRE(Game.Find(Copy).IsValid());
    CHECK(Game.CountBulbs(Copy) == 1u);
    CheckOpensAfterSave(Game);
    REQUIRE(Game.Find(Copy).IsValid());
    CHECK(Game.CountBulbs(Copy) == 1u);
}

TEST_CASE("One unreadable prefab file does not keep the rest of a scene from opening", "[agent][prefab][reopen]") {
    const Yard Files;
    const bool Broken = GENERATE(false, true);
    CAPTURE(Broken);
    if (Broken) {
        std::ofstream(Files.FileOf(Yard::LampPath)) << "{";
    } else {
        std::filesystem::remove(Files.FileOf(Yard::LampPath));
    }
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-missing-prefab");
    Config.GameContentRootDirectory = Files.GameRoot.Path.string();
    runtime::Runtime Engine;
    SECTION("opened later") {
        REQUIRE(Engine.Initialize(Config));
        const core::Result<void> Opened = Engine.LoadScene(Yard::YardPath);
        INFO(test::WhyFailed(Opened));
        CHECK(Opened.has_value());
    }
    SECTION("the scene the Editor starts with") {
        Config.InitialScenePath = std::string(Yard::YardPath);
        const core::Result<void> Started = Engine.Initialize(Config);
        INFO(test::WhyFailed(Started));
        CHECK(Started.has_value());
    }
    if (Engine.IsInitialized()) {
        CHECK(Engine.GetWorld().FindEntityByName("Post").IsValid());
    }
    Engine.Shutdown();
}
