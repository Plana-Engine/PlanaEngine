// Undo and redo of the steps that wrote or changed a prefab file, and what a prefab change does to a scene that uses
// it.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "PrefabYard.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/EntityRef.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Yard = test::PrefabYard;

constexpr std::string_view PostPrefabPath = "game://prefabs/post.prefab.json";

void MakePostPrefab(Yard& Game) {
    Game.Do("prefab_create", {{"uuid", Yard::PostUuid}, {"path", PostPrefabPath}});
    REQUIRE(std::filesystem::exists(Game.FileOf(PostPrefabPath)));
}

void CheckReopens(Yard& Game) {
    const core::Result<void> Opened = Game.Reopen();
    INFO("reopen: " << test::WhyFailed(Opened));
    REQUIRE(Opened.has_value());
    CHECK(Game.Find(Yard::PostUuid).IsValid());
}

}  // namespace

TEST_CASE("Undo of a made prefab keeps what others need of its file", "[agent][prefab][undo][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    MakePostPrefab(Game);

    SECTION("work done on the file since") {
        core::Json File = test::ValueOf(core::Json::Parse(Game.ReadText(PostPrefabPath)));
        File["entities"][0u]["components"]["PointLight"] = core::Json::MakeObject();
        Game.Write(PostPrefabPath, File);
        const std::string Worked = Game.ReadText(PostPrefabPath);
        Game.Attempt("edit_undo");
        CHECK(Game.ReadText(PostPrefabPath) == Worked);
    }
    SECTION("a saved scene that points to it, left without another save") {
        Game.Do("scene_save");
        Game.Do("edit_undo");
        CheckReopens(Game);
    }
}

TEST_CASE(
    "Undo of a made prefab after the scene was loaded again leaves no instance without its file",
    "[agent][prefab][undo][reopen]"
) {
    Yard Game;
    REQUIRE(Game.Open());
    MakePostPrefab(Game);
    SECTION("Play and Stop") {
        Game.Play();
        Game.Do("sim_stop");
    }
    SECTION("saved and opened again") {
        Game.Do("scene_save");
        Game.Do("scene_reload");
    }
    Game.Attempt("edit_undo");
    Game.Do("scene_save");
    CheckReopens(Game);
}

TEST_CASE("Undo of a prefab file step leaves the other instances linked to their prefab", "[agent][prefab][undo]") {
    Yard Game;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-prefab-undo");
    Config.EnableHotReload = true;
    REQUIRE(Game.Open(Config));
    REQUIRE(Game.GetEngine().PollHotReload() == 0u);  // watches the prefab from now on
    MakePostPrefab(Game);
    Game.Do("edit_undo");

    SECTION("a part still belongs to its instance") {
        const world::EntityId Bulb = Game.Find(Game.GetBulb(Yard::FirstLampUuid));
        CHECK(world::IsPrefabInstanceMember(Game.GetWorld(), Bulb));
    }
    SECTION("a save of the prefab elsewhere still reaches the instances") {
        core::Json Raised = Yard::MakeLamp();
        Raised["entities"][1u]["components"]["Transform"]["position"] = {5.0, 1.0, 0.0};
        Game.Write(Yard::LampPath, Raised);
        CHECK(Game.GetEngine().PollHotReload() == 1u);
        CHECK(Game.GetX(Game.GetBulb(Yard::FirstLampUuid)) == 5.0);
    }
    SECTION("a duplicate has its parts once after a save") {
        const std::string Copy = Game.Make("entity_duplicate", {{"uuid", Yard::FirstLampUuid}});
        Game.Do("scene_save");
        CheckReopens(Game);
        CHECK(Game.CountBulbs(Copy) == 1u);
    }
}

TEST_CASE("A made prefab with parts can be undone, saved, redone and saved", "[agent][prefab][undo][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do("entity_spawn", {{"name", "Flag"}, {"components", {{"ChildOf", {{"parent", Yard::PostUuid}}}}}});
    MakePostPrefab(Game);
    Game.Do("edit_undo");
    Game.Do("scene_save");
    Game.Do("edit_redo");
    Game.Do("scene_save");
    CheckReopens(Game);
    CHECK(Game.ListChildrenNamed(Yard::PostUuid, "Flag").size() == 1u);
}

TEST_CASE(
    "Undo of a reply that changed and saved a prefab part takes it back in every instance",
    "[agent][prefab][undo]"
) {
    Yard Game;
    REQUIRE(Game.Open());
    const agent::EditSource Chat = agent::EditSource::Agent("chat");
    agent::UndoStack& Undo = Game.GetCommands().GetUndoStack();
    Undo.BeginGroup(Chat);
    const core::Json Raise{
        {"uuid", Game.GetBulb(Yard::FirstLampUuid)},
        {"components", {{"Transform", {{"position", {5.0, 1.0, 0.0}}}}}},
    };
    REQUIRE(Game.GetCommands().Invoke("entity_patch", Raise, Chat));
    REQUIRE(Game.GetCommands().Invoke("scene_save", core::Json::MakeObject(), Chat));
    Undo.EndGroup(Chat);
    REQUIRE(Game.GetX(Game.GetBulb(Yard::SecondLampUuid)) == 5.0);

    CHECK(Undo.Undo(Game.GetEngine()).Problems.empty());
    CHECK(Game.GetX(Game.GetBulb(Yard::FirstLampUuid)) == 0.0);
    CHECK(Game.GetX(Game.GetBulb(Yard::SecondLampUuid)) == 0.0);
}

TEST_CASE("An undone delete of an instance deletes nothing in its prefab", "[agent][prefab][undo]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do("entity_despawn", {{"uuid", Yard::FirstLampUuid}});
    Game.MoveTo(Yard::PostUuid, 1.0);
    Game.Do("scene_save", {{"uuids", {Yard::PostUuid}}});
    Game.Do("edit_undo");
    Game.Do("edit_undo");
    REQUIRE(Game.CountBulbs(Yard::FirstLampUuid) == 1u);

    for (const auto& [Id, Edits] : Game.GetEngine().GetSceneEdits().GetEntityEdits()) {
        INFO(Id.ToString() << " is in the world");
        CHECK_FALSE(Edits.Kind == world::EntityEditKind::Despawned);
    }
    Game.Do("scene_save");
    CHECK(Game.CountBulbs(Yard::FirstLampUuid) == 1u);
    CHECK(Game.CountBulbs(Yard::SecondLampUuid) == 1u);
    CHECK(test::ValueOf(core::Json::Parse(Game.ReadText(Yard::LampPath)))["entities"].Size() == 2u);
}

TEST_CASE("An instance the game spawned, deleted while playing, deletes nothing in its prefab", "[agent][prefab]") {
    Yard Game;
    REQUIRE(Game.Open());
    const auto SpawnLamp = [&Game] {
        Game.Play();
        world::World& World = Game.GetEngine().GetWorld();
        const world::EntityRef Lamp = World.GetCommands().SpawnPrefab(core::PrefabPath(Yard::LampPath), {});
        World.ApplyCommands();
        return Lamp.Id.ToString();
    };
    const std::string Spawned = SpawnLamp();
    REQUIRE(Game.CountBulbs(Spawned) == 1u);
    Game.Do("entity_despawn", {{"uuid", Spawned}});
    SECTION("undone") {
        Game.Do("edit_undo");
        CHECK(Game.GetWorld().IsSpawnedAtRuntime(Game.Find(Spawned)));
    }
    SECTION("the next play spawns it again under the same uuid") {
        Game.Do("sim_stop");
        REQUIRE(SpawnLamp() == Spawned);
    }
    Game.Do("scene_save");
    CHECK(Game.CountBulbs(Spawned) == 1u);
    CHECK(test::ValueOf(core::Json::Parse(Game.ReadText(Yard::LampPath)))["entities"].Size() == 2u);
    CHECK(test::ValueOf(core::Json::Parse(Game.ReadText(Yard::YardPath)))["entities"].Size() == 3u);
}

TEST_CASE("Undo of a deleted and saved prefab part treats every instance the same", "[agent][prefab][undo]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do("entity_despawn", {{"uuid", Game.GetBulb(Yard::FirstLampUuid)}});
    Game.Do("scene_save");
    REQUIRE(Game.CountBulbs(Yard::SecondLampUuid) == 0u);

    Game.Do("edit_undo");
    CHECK(Game.CountBulbs(Yard::FirstLampUuid) == 1u);
    SECTION("saved at once") {}
    SECTION("saved after Play and Stop") {
        Game.Play();
        Game.Do("sim_stop");
        CHECK(Game.CountBulbs(Yard::FirstLampUuid) == 1u);
    }
    SECTION("saved after it was deleted and put back once more, with a save in between") {
        Game.Do("edit_redo");
        Game.MoveTo(Yard::PostUuid, 1.0);
        Game.Do("scene_save");
        Game.Do("edit_undo");
        Game.Do("edit_undo");
    }
    Game.Do("scene_save");
    CHECK(Game.CountBulbs(Yard::FirstLampUuid) == 1u);
    CHECK(Game.CountBulbs(Yard::SecondLampUuid) == 1u);
    CHECK(test::ValueOf(core::Json::Parse(Game.ReadText(Yard::LampPath)))["entities"].Size() == 2u);
    CHECK(test::ValueOf(core::Json::Parse(Game.ReadText(Yard::YardPath)))["entities"].Size() == 3u);
    CheckReopens(Game);
    CHECK(Game.CountBulbs(Yard::FirstLampUuid) == 1u);
}

TEST_CASE("A part removed from a prefab file leaves the scene's own entities under it in place", "[agent][prefab]") {
    Yard Game;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-prefab-part-removed");
    Config.EnableHotReload = true;
    REQUIRE(Game.Open(Config));
    REQUIRE(Game.GetEngine().PollHotReload() == 0u);  // watches the prefab from now on
    const std::string Moth = Game.Make(
        "entity_spawn",
        {{"name", "Moth"},
         {"components",
          {{"Transform", {{"position", {0.0, 0.5, 0.0}}}},
           {"ChildOf", {{"parent", Game.GetBulb(Yard::SecondLampUuid)}}}}}}
    );
    SECTION("the file changed, and the scene was saved") {
        Game.Do("scene_save");
        Game.Write(Yard::LampPath, Yard::MakeLamp(false));
        REQUIRE(Game.GetEngine().PollHotReload() == 1u);
        CHECK(Game.GetEngine().GetSceneEdits().GetEntityCount() == 1u);
    }
    SECTION("the file changed, and the scene was not saved yet") {
        Game.Write(Yard::LampPath, Yard::MakeLamp(false));
        REQUIRE(Game.GetEngine().PollHotReload() == 1u);
    }
    SECTION("the part was deleted in another instance") {
        Game.Do("entity_despawn", {{"uuid", Game.GetBulb(Yard::FirstLampUuid)}});
    }
    Game.Do("scene_save");
    CHECK(Game.GetEngine().GetSceneEdits().IsEmpty());
    REQUIRE(Game.CountBulbs(Yard::SecondLampUuid) == 0u);
    CheckReopens(Game);
    REQUIRE(Game.Find(Moth).IsValid());
    const auto& Placed = Game.GetWorld().Get<world::TransformComponent>(Game.Find(Moth));
    CHECK(Placed.Position.Y == 1.5);
    CHECK(Game.ListChildrenNamed(Yard::SecondLampUuid, "Moth") == std::vector<std::string>{Moth});
}
