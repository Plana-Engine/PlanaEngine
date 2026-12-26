// Play, Stop and a rewind load the scene again; what the person changed, can undo and has selected goes on.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "PrefabYard.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameState.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Yard = test::PrefabYard;

constexpr std::string_view OtherPath = "game://scenes/other.scene.json";

void OpenToPlay(Yard& Game) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-undo-across-play");
    Config.EnableHotReload = true;
    Config.InputRecording = runtime::InputRecordingMode::InputAndKeyframes;
    REQUIRE(Game.Open(Config));
}

}  // namespace

TEST_CASE("Stop keeps the undo steps of the edits before and during Play", "[agent][undo][play_stop]") {
    Yard Game;
    OpenToPlay(Game);
    Game.MoveTo(Yard::PostUuid, 7.0);
    Game.PlayAndPause(3);
    const std::string Bulb = Game.GetBulb(Yard::FirstLampUuid);
    Game.MoveTo(Bulb, 5.0);
    Game.Do("entity_despawn", {{"uuid", Yard::SecondLampUuid}});
    Game.Do("sim_stop");

    CHECK(Game.Undo()["problems"].IsEmpty());
    CHECK(Game.HasEntity(Yard::SecondLampUuid));
    CHECK(Game.CountBulbs(Yard::SecondLampUuid) == 1u);
    CHECK(Game.Undo()["problems"].IsEmpty());
    CHECK(Game.GetX(Bulb) == 0.0);
    CHECK(Game.GetX(Yard::PostUuid) == 7.0);
    CHECK(Game.Undo()["problems"].IsEmpty());
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
    CHECK_FALSE(Game.HasEdits());

    for (u32 Step = 0; Step < 3; ++Step) {
        CHECK(Game.Do("edit_redo")["problems"].IsEmpty());
    }
    CHECK(Game.GetX(Yard::PostUuid) == 7.0);
    CHECK(Game.GetX(Bulb) == 5.0);
    CHECK_FALSE(Game.HasEntity(Yard::SecondLampUuid));
}

TEST_CASE("Undo after Stop puts back the scene's value, not the one the game had moved it to", "[agent][undo]") {
    Yard Game;
    OpenToPlay(Game);
    Game.Play(2);
    Game.GetEngine().GetWorld().AddOrReplace<world::TransformComponent>(
        Game.Find(Yard::PostUuid),
        world::TransformComponent{.Position = {3.0, 0.0, 0.0}}
    );
    Game.MoveTo(Yard::PostUuid, 9.0);
    Game.Do("sim_stop");
    CHECK(Game.GetX(Yard::PostUuid) == 9.0);
    Game.Undo();
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
    CHECK_FALSE(Game.HasEdits());
}

TEST_CASE("An edit of the scene Stop returns to waits for Stop to be undone", "[agent][undo][play_stop]") {
    Yard Game;
    OpenToPlay(Game);
    core::Json Other = Yard::MakeYard();
    Other["scene_name"] = "other";
    Game.Write(OtherPath, Other);
    Game.MoveTo(Yard::PostUuid, 7.0);
    Game.Play();
    Game.GetEngine().GetWorld().SendRequest(gameplay::SceneLoadRequest{.Path = core::ScenePath(OtherPath)});
    REQUIRE(Game.GetEngine().StepFrames(3) == 3u);
    REQUIRE(Game.GetEngine().GetLoadedScenePath() == OtherPath);

    CHECK_FALSE(Game.Undo()["problems"].IsEmpty());
    Game.Do("sim_stop");
    CHECK(Game.GetX(Yard::PostUuid) == 7.0);
    CHECK(Game.Undo()["problems"].IsEmpty());
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
}

TEST_CASE("A scene saved under another name goes on in the new file", "[agent][undo][scene]") {
    Yard Game;
    OpenToPlay(Game);
    Game.MoveTo(Yard::PostUuid, 7.0);
    const world::EntityId Post = Game.Find(Yard::PostUuid);
    Game.Do("scene_save", {{"path", OtherPath}});
    Game.GetEngine().ContinueSceneIn(OtherPath, {});
    CHECK(Game.GetEngine().GetLoadedScenePath() == OtherPath);
    CHECK_FALSE(Game.HasEdits());
    CHECK(Game.Find(Yard::PostUuid) == Post);

    CHECK(Game.Undo()["problems"].IsEmpty());
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
    Game.Do("scene_save");
    REQUIRE(Game.GetEngine().LoadScene(OtherPath));
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
}

TEST_CASE("A rewind keeps the edits made since the play began", "[agent][rewind]") {
    Yard Game;
    OpenToPlay(Game);
    const auto PlayToKeyframe = [&Game](bool WithKeyframes) {
        Game.PlayAndPause(WithKeyframes ? 300 : 30);
    };
    bool WithKeyframes = false;
    SECTION("from the scene start") {}
    SECTION("from a keyframe") {
        WithKeyframes = true;
    }
    Game.MoveTo(Yard::PostUuid, 1.0);
    PlayToKeyframe(WithKeyframes);
    const std::string Bulb = Game.GetBulb(Yard::FirstLampUuid);
    const std::string Made = Game.Make("entity_spawn", {{"name", "Fence"}});
    Game.MoveTo(Yard::PostUuid, 7.0);
    Game.MoveTo(Bulb, 5.0);
    Game.Do("entity_despawn", {{"uuid", Yard::SecondLampUuid}});

    Game.RewindTo(WithKeyframes ? 4.8 : 0.4);
    CHECK(Game.GetX(Yard::PostUuid) == 7.0);
    CHECK(Game.GetX(Bulb) == 5.0);
    CHECK(Game.HasEntity(Made));
    CHECK_FALSE(Game.HasEntity(Yard::SecondLampUuid));

    for (u32 Step = 0; Step < 4; ++Step) {
        CHECK(Game.Undo()["problems"].IsEmpty());
    }
    CHECK(Game.GetX(Yard::PostUuid) == 1.0);
    CHECK(Game.HasEntity(Yard::SecondLampUuid));
    CHECK_FALSE(Game.HasEntity(Made));
    Game.Do("sim_stop");
    CHECK(Game.GetX(Yard::PostUuid) == 1.0);
}

TEST_CASE("A drag stays one undo step while an AI edits something else", "[agent][undo]") {
    Yard Game;
    OpenToPlay(Game);
    agent::UndoStack& Undo = Game.GetCommands().GetUndoStack();
    Undo.BeginGroup(agent::EditSource::Human());
    Game.MoveTo(Yard::PostUuid, 1.0);
    Game.MoveAsAgent(Yard::FirstLampUuid, 20.0);
    Game.MoveTo(Yard::PostUuid, 2.0);
    Undo.EndGroup(agent::EditSource::Human());
    REQUIRE(Undo.GetSteps().size() == 2u);

    Game.Undo();
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
    CHECK(Game.GetX(Yard::FirstLampUuid) == 20.0);
    CHECK(Game.GetEngine().GetSceneEdits().GetEntityCount() == 1u);
    Game.Undo();
    CHECK(Game.GetX(Yard::FirstLampUuid) == 2.0);
    CHECK_FALSE(Game.HasEdits());
}

TEST_CASE("The person cannot undo half an answer the AI is still giving", "[agent][undo]") {
    Yard Game;
    OpenToPlay(Game);
    agent::UndoStack& Undo = Game.GetCommands().GetUndoStack();
    Undo.BeginGroup(agent::EditSource::Agent("ai"));
    Game.MoveAsAgent(Yard::PostUuid, 1.0);
    CHECK_FALSE(Game.Try("edit_undo", core::Json::MakeObject()).has_value());
    CHECK(Game.GetX(Yard::PostUuid) == 1.0);
    Undo.EndGroup(agent::EditSource::Agent("ai"));
    Game.Undo();
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
}

TEST_CASE("The screen keeps the unsaved edits when the file changes outside", "[agent][outside_change]") {
    Yard Game;
    OpenToPlay(Game);
    REQUIRE(Game.GetEngine().PollHotReload() == 0u);  // watches the prefab from now on
    const std::string Bulb = Game.GetBulb(Yard::FirstLampUuid);
    Game.MoveTo(Yard::PostUuid, 1.0);
    Game.MoveTo(Bulb, 5.0);
    Game.Do("entity_despawn", {{"uuid", Yard::SecondLampUuid}});
    SECTION("the scene") {
        core::Json Changed = Yard::MakeYard();
        Changed["entities"][0]["components"]["Transform"]["position"] = {5.0, 0.0, 0.0};
        Changed["entities"][1]["components"]["Transform"]["position"] = {8.0, 0.0, 0.0};
        Game.Write(Yard::YardPath, Changed);
        REQUIRE(Game.GetEngine().PollHotReload() == 1u);
        CHECK(Game.GetX(Yard::FirstLampUuid) == 8.0);
    }
    SECTION("the prefab") {
        core::Json Changed = Yard::MakeLamp();
        Changed["entities"][1]["components"]["Transform"]["position"] = {3.0, 1.0, 0.0};
        Game.Write(Yard::LampPath, Changed);
        REQUIRE(Game.GetEngine().PollHotReload() == 1u);
    }
    CHECK(Game.GetX(Yard::PostUuid) == 1.0);
    CHECK(Game.GetX(Bulb) == 5.0);
    CHECK_FALSE(Game.HasEntity(Yard::SecondLampUuid));
}

TEST_CASE("An edit of an entity the file lost outside stays unsaved", "[agent][outside_change]") {
    Yard Game;
    OpenToPlay(Game);
    Game.MoveTo(Yard::PostUuid, 1.0);
    core::Json Changed = Yard::MakeYard();
    Changed["entities"].EraseElement(0);
    Game.Write(Yard::YardPath, Changed);
    REQUIRE(Game.GetEngine().PollHotReload() == 1u);
    CHECK_FALSE(Game.HasEntity(Yard::PostUuid));
    CHECK(Game.Do("scene_save")["skipped_uuids"].Size() == 1u);
    CHECK(Game.HasEdits());
    Game.Do("scene_discard", {{"uuids", {Yard::PostUuid}}});
    CHECK_FALSE(Game.HasEdits());
}

TEST_CASE("A value set back to the file's is no unsaved change", "[agent][unsaved]") {
    Yard Game;
    OpenToPlay(Game);
    SECTION("typed back") {
        Game.MoveTo(Yard::PostUuid, 1.0);
        CHECK(Game.HasEdits());
        Game.MoveTo(Yard::PostUuid, 0.0);
    }
    SECTION("renamed back") {
        const std::string Name = Game.Do("entity_get", {{"uuid", Yard::PostUuid}}).StringOr("name");
        Game.Do("entity_patch", {{"uuid", Yard::PostUuid}, {"set_name", "Pole"}});
        CHECK(Game.HasEdits());
        Game.Do("entity_patch", {{"uuid", Yard::PostUuid}, {"set_name", Name}});
    }
    SECTION("undone after a save, then redone") {
        Game.MoveTo(Yard::PostUuid, 1.0);
        Game.Do("scene_save");
        CHECK(Game.Undo()["problems"].IsEmpty());
        CHECK(Game.HasEdits());
        CHECK(Game.Do("edit_redo")["problems"].IsEmpty());
    }
    CHECK_FALSE(Game.HasEdits());
}

TEST_CASE("Undoing an edit made in Play leaves the scene what it had, not what play made of it", "[agent][play_stop]") {
    Yard Game;
    OpenToPlay(Game);
    Game.PlayAndPause(3);
    world::World& World = Game.GetEngine().GetWorld();
    const core::Uuid Post = test::ValueOf(core::Uuid::Parse(Yard::PostUuid));
    // As a system would.
    World.AddOrReplace<world::TransformComponent>(
        World.FindEntityByUuid(Post),
        world::TransformComponent{.Position = core::WorldPosition64{4.0, 0.0, 0.0}}
    );
    Game.MoveTo(Yard::PostUuid, 9.0);
    CHECK(Game.Undo()["problems"].IsEmpty());
    CHECK(Game.GetX(Yard::PostUuid) == 4.0);
    CHECK_FALSE(Game.HasEdits());
    Game.Do("sim_stop");
    CHECK(Game.GetX(Yard::PostUuid) == 0.0);
}

TEST_CASE("Who made a change stays known after Stop", "[agent][scene_changes][play_stop]") {
    Yard Game;
    OpenToPlay(Game);
    Game.MoveAsAgent(Yard::PostUuid, 3.0);
    Game.PlayAndPause(3);
    Game.Do("sim_stop");
    const core::Json Change = Game.Do("scene_changes")["entities"][0]["changes"][0];
    CHECK(Change["by"] == "agent");
    CHECK(Change["in_file"] == "[0.0,0.0,0.0]");
    CHECK(Change["now"] == "[3.0,0.0,0.0]");
}
