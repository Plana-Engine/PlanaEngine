// Play and Stop (ARCHITECTURE 3.7, Edit/Play split): Stop puts back the world play began in, keeping every unsaved
// scene edit, those made while playing included.

#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "ThirdPersonSampleSession.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameState.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"

namespace {

using namespace plana;

void PlayFrames(runtime::Runtime& Engine, u64 Count) {
    for (u64 Index = 0; Index < Count; ++Index) {
        platform::InputFrame Frame{};
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;
        Frame.SetKeyDown(platform::KeyCode::KeyW, true);
        Frame.MoveAxis = core::Vec2{0.3f, 0.0f};
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrames(1) == 1u);
    }
}

core::Json Invoke(agent::AgentDispatcher& Dispatcher, const std::string& Tool, const core::Json& Params) {
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    const bool Ok = test::InvokeTool(Dispatcher, Tool, Params, Result, ErrorCode, Error);
    INFO(Tool << " -> " << Error);
    REQUIRE(Ok);
    return Result;
}

void TintCrate(runtime::Runtime& Engine, agent::AgentDispatcher& Dispatcher, core::Vec4 Tint) {
    (void)Invoke(
        Dispatcher,
        "entity_patch",
        {{"uuid", test::UuidOfNamed(Engine.GetWorld(), "Crate1")},
         {"components", {{"MaterialOverride", {{"tint_color", {Tint.x, Tint.y, Tint.z, Tint.w}}}}}}}
    );
}

[[nodiscard]] core::Vec4 CrateTint(const runtime::Runtime& Engine) {
    const world::World& World = Engine.GetWorld();
    const auto* const Override = World.TryGet<world::MaterialOverrideComponent>(World.FindEntityByName("Crate1"));
    return Override != nullptr ? Override->TintColor : core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
}

// The sample spawns the player's character on the first tick that moves game time.
[[nodiscard]] bool HasPlayer(const runtime::Runtime& Engine) {
    return Engine.GetWorld().FindEntityByName("PlayerMannequin").IsValid();
}

}  // namespace

TEST_CASE(
    "Stop puts the world back as it was at Play, and the edits made before Play are still unsaved",
    "[runtime][agent][play_stop][slow]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const core::Vec4 EditedTint{0.8f, 0.4f, 0.2f, 1.0f};
    // Opens the scene, edits it while paused (no game time passes, so play has not started) and leaves it at Play.
    const auto EditBeforePlay = [&EditedTint](runtime::Runtime& Engine, agent::AgentDispatcher& Dispatcher) {
        Engine.SetSimulationPaused(true);
        REQUIRE(Engine.StepFrames(2) == 2u);
        CHECK_FALSE(Engine.HasPlayStarted());
        CHECK(Invoke(Dispatcher, "sim_stop", core::Json::MakeObject())["stopped"] == false);
        TintCrate(Engine, Dispatcher, EditedTint);
        REQUIRE(Engine.StepFrames(2) == 2u);
        REQUIRE_FALSE(HasPlayer(Engine));
    };

    // The same scene and edits that never played, a few paused ticks on.
    std::string NeverPlayedHash;
    {
        test::ThirdPersonSampleSession Reference(test::SampleSessionStart::BeforeFirstTick);
        REQUIRE(Reference.Initialized);
        agent::EditorCommandRegistry Commands(Reference.Engine);
        agent::AgentDispatcher Dispatcher(Commands, "test");
        EditBeforePlay(Reference.Engine, Dispatcher);
        REQUIRE(Reference.Engine.StepFrames(2) == 2u);
        NeverPlayedHash = Reference.Engine.ComputeSimulationStateHash();
    }

    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    EditBeforePlay(Engine, Dispatcher);
    const core::Json EditsBeforePlay = Engine.GetSceneEdits().ToJson();
    REQUIRE_FALSE(Engine.GetSceneEdits().IsEmpty());

    // Play spawns the player's character and moves it.
    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 90);
    CHECK(Engine.HasPlayStarted());
    CHECK(HasPlayer(Engine));

    const core::Json Stopped = Invoke(Dispatcher, "sim_stop", core::Json::MakeObject());
    CHECK(Stopped["stopped"] == true);
    CHECK(Engine.IsSimulationPaused());
    CHECK_FALSE(Engine.HasPlayStarted());
    CHECK(Engine.GetRewindTimeline().LengthSec == 0.0);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(Engine.ComputeSimulationStateHash() == NeverPlayedHash);
    CHECK_FALSE(HasPlayer(Engine));
    CHECK(CrateTint(Engine) == EditedTint);
    CHECK(Engine.GetSceneEdits().ToJson() == EditsBeforePlay);
}

TEST_CASE("Stop keeps the edits made while playing and drops what the game changed", "[runtime][agent][play_stop]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    REQUIRE(Engine.GetSceneEdits().IsEmpty());

    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 30);
    REQUIRE(HasPlayer(Engine));
    const core::Vec4 PlayTint{0.1f, 0.7f, 0.3f, 1.0f};
    TintCrate(Engine, Dispatcher, PlayTint);
    (void)Invoke(Dispatcher, "entity_spawn", {{"name", "PlacedWhilePlaying"}});
    PlayFrames(Engine, 30);
    // A rewind inside the play changes nothing about where Stop goes back to.
    (void)Invoke(Dispatcher, "sim_rewind", {{"time_sec", 0.1}});

    CHECK(Invoke(Dispatcher, "sim_stop", core::Json::MakeObject())["stopped"] == true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK_FALSE(HasPlayer(Engine));
    CHECK(CrateTint(Engine) == PlayTint);
    CHECK(Engine.GetWorld().FindEntityByName("PlacedWhilePlaying").IsValid());
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 2u);
}

TEST_CASE("Rewind and Stop keep an unsaved move of an entity the scene file names", "[runtime][agent][play_stop]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Move = [&](const std::string& Name, f64 Height) {
        (void)Invoke(
            Dispatcher,
            "entity_patch",
            {{"uuid", test::UuidOfNamed(Engine.GetWorld(), Name)},
             {"components", {{"Transform", {{"position", {20.0, Height, 20.0}}}}}}}
        );
    };
    const auto HeightOf = [&Engine](std::string_view Name) {
        const world::World& World = Engine.GetWorld();
        return World.Get<world::TransformComponent>(World.FindEntityByName(Name)).Position.Y;
    };

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    Move("Riser1", 3.0);
    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 30);
    (void)Invoke(Dispatcher, "sim_rewind", {{"time_sec", 0.1}});
    CHECK(HeightOf("Riser1") == 3.0);

    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 5);
    Move("Riser2", 4.0);
    const core::Json Stopped = Invoke(Dispatcher, "sim_stop", core::Json::MakeObject());
    CHECK(Stopped["skipped_edit_entities"].IsEmpty());
    CHECK(HeightOf("Riser1") == 3.0);
    CHECK(HeightOf("Riser2") == 4.0);
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 2u);
}

TEST_CASE("Unsaved edits outlive the scenes the game loads while playing", "[runtime][agent][play_stop]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const std::string StartScene = Engine.GetLoadedScenePath();
    const core::ScenePath OtherScene("engine://scenes/default_sandbox.scene.json");
    const auto LoadFromGame = [&Engine](const core::ScenePath& Scene) {
        Engine.GetWorld().SendRequest(gameplay::SceneLoadRequest{.Path = Scene});
        PlayFrames(Engine, 2);
    };

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    const core::Vec4 EditedTint{0.8f, 0.4f, 0.2f, 1.0f};
    TintCrate(Engine, Dispatcher, EditedTint);
    const core::Json Edits = Engine.GetSceneEdits().ToJson();
    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 5);

    SECTION("the game restarts its scene") {
        LoadFromGame({});
        CHECK(Engine.GetLoadedScenePath() == StartScene);
        CHECK(CrateTint(Engine) == EditedTint);
        CHECK(Engine.GetSceneEdits().ToJson() == Edits);
    }
    SECTION("the game goes to another scene") {
        LoadFromGame(OtherScene);
        CHECK(Engine.GetLoadedScenePath() == OtherScene.GetPath());
        CHECK(Engine.GetSceneEdits().IsEmpty());
    }
    SECTION("the game comes back from another scene") {
        LoadFromGame(OtherScene);
        LoadFromGame(core::ScenePath(StartScene));
        CHECK(CrateTint(Engine) == EditedTint);
        CHECK(Engine.GetSceneEdits().ToJson() == Edits);
    }
    SECTION("the world is rebuilt in another scene") {
        LoadFromGame(OtherScene);
        REQUIRE(Engine.RebuildWorld());
        CHECK(Engine.GetLoadedScenePath() == OtherScene.GetPath());
    }

    const core::Json Stopped = Invoke(Dispatcher, "sim_stop", core::Json::MakeObject());
    CHECK(Stopped["stopped"] == true);
    CHECK(Stopped["discarded_edited_entities"] == 0);
    CHECK(Engine.GetLoadedScenePath() == StartScene);
    CHECK(Engine.GetStats().SimTicksExecuted == 2u);
    CHECK(CrateTint(Engine) == EditedTint);
    CHECK(Engine.GetSceneEdits().ToJson() == Edits);
}
