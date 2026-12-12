#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "PlayerInputGameModule.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// AgentDispatcher tools that tune and play a running game: live tuning across domains and direct gameplay.

TEST_CASE("AgentDispatcher multi-domain live tuning, repeat inputs, and subsystem inspect", "[agent][tuning]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config =
        plana::test::MakeHeadlessConfig("plana-agent-tuning", PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json");
    Config.GameModule = &plana::test::SharedPlayerInputGameModule();
    REQUIRE(Engine.Initialize(Config));
    agent::AgentDispatcher Dispatcher(Engine);

    // 1. Inspect the physics, animation, input and camera rig subsystems.
    for (const char* Subsystem : {"physics", "anim", "input", "camera_rig"}) {
        const core::Json Response = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "subsystem_inspect"},
            {"params", {{"subsystem", Subsystem}}},
        });
        REQUIRE(Response.Contains("result"));
    }

    // 2. Every tuning domain (subsystem_inspect tuning), tuning_patch + transactional rollback.
    const core::Json AllTuning = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "subsystem_inspect"},
        {"params", {{"subsystem", "tuning"}}},
    });
    REQUIRE(AllTuning.Contains("result"));
    CHECK(AllTuning["result"].Contains("ragdoll"));
    CHECK(AllTuning["result"].Contains("character"));
    CHECK(AllTuning["result"].Contains("camera"));
    CHECK(AllTuning["result"].Contains("surface_materials"));
    CHECK(AllTuning["result"].Contains("input_actions"));

    const core::Json BadCharacterPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tuning_patch"},
        {"params", {{"domain", "character"}, {"patch", {{"max_slope_angle_deg", 5.0f}}}}},
    });
    CHECK(BadCharacterPatch.Contains("error"));

    const core::Json GoodCharacterPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "tuning_patch"},
        {"params", {{"domain", "character"}, {"patch", {{"max_slope_angle_deg", 46.0f}}}}},
    });
    REQUIRE(GoodCharacterPatch.Contains("result"));
    CHECK(
        Engine.GetPhysicsWorld().GetCharacterTuning().GetProfile("default"_id).MaxSlopeAngleDeg.Value ==
        Catch::Approx(46.0f)
    );

    // A patch holds fields only: the file format, fields next to 'patch', an unknown profile and a profile on a
    // domain without profiles are refused.
    for (const core::Json& RefusedParams : {
             core::Json{{"domain", "character"}, {"max_slope_angle_deg", 47.0f}},
             core::Json{{"domain", "character"}, {"patch", {{"profiles", {{"default", core::Json::MakeObject()}}}}}},
             core::Json{{"domain", "character"}, {"patch", {{"max_slope_angle_deg", 47.0f}}}, {"profile", "tank"}},
             core::Json{{"domain", "surface_materials"}, {"patch", core::Json::MakeObject()}, {"profile", "default"}},
         }) {
        const core::Json Refused = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 6},
            {"method", "tuning_patch"},
            {"params", RefusedParams},
        });
        INFO(core::ToCompactJsonText(RefusedParams));
        CHECK(Refused.Contains("error"));
    }
    // Domains without profiles take their fields the same way.
    for (const core::Json& AcceptedParams : {
             core::Json{{"domain", "surface_materials"}, {"patch", {{"Ice", {{"friction", 0.05f}}}}}},
             core::Json{{"domain", "input_actions"}, {"patch", {{"default_context", "Default"}}}},
         }) {
        const core::Json Accepted = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 7},
            {"method", "tuning_patch"},
            {"params", AcceptedParams},
        });
        INFO(core::ToCompactJsonText(AcceptedParams));
        CHECK(Accepted.Contains("result"));
    }
    CHECK(
        Engine.GetPhysicsWorld().GetCharacterTuning().GetProfile("default"_id).MaxSlopeAngleDeg.Value ==
        Catch::Approx(46.0f)
    );

    // 3. Scripted sim_step with 'repeat': the player walks forward after a short wait.
    const world::EntityId Hero = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().TryGet<world::TransformComponent>(Hero)->Position;
    const core::Json StepResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 5},
        {"method", "sim_step"},
        {"params",
         {
             {"frames", 120},
             {"inputs",
              core::Json::MakeArray({
                  {{"repeat", 30}},
                  {{"move_axis", {0.0f, 1.0f}}, {"repeat", 90}},
              })},
         }},
    });
    REQUIRE(StepResponse.Contains("result"));
    CHECK(StepResponse["result"]["frames_executed"].AsU64().value_or(0) == 120ULL);
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(Hero)->Position.DistanceSquaredTo(StartPosition) > 1.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("AgentDispatcher AI direct gameplay: action-name inputs, game Inspect, step + observe", "[agent]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config =
        plana::test::MakeHeadlessConfig("plana-agent-direct-play", "game://scenes/third_person_sample.scene.json");
    Config.GameModule = &Module;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    test::StepJoinTick(Engine);
    agent::AgentDispatcher Dispatcher(Engine);

    const auto Call = [&Dispatcher](const char* Method, core::Json Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", std::move(Params)},
        });
    };

    // Game-rule state is visible before playing.
    const core::Json Game = Call("subsystem_inspect", {{"subsystem", "game"}});
    REQUIRE(Game.Contains("result"));
    CHECK(Game["result"]["active"] == "third_person_sample");
    REQUIRE(Game["result"]["state"]["runners"].Size() >= 1u);
    CHECK(Game["result"]["state"]["runners"][0]["finished"] == false);
    CHECK(Engine.Inspect()["game_module"]["state"]["runners"].Size() >= 1u);

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().TryGet<world::TransformComponent>(Player)->Position;
    const u64 FramesBefore = Engine.GetStats().FramesExecuted;

    // Bad requests fail before any frame runs.
    const core::Json UnknownAction =
        Call("sim_step", {{"frames", 10}, {"inputs", core::Json::MakeArray({{{"actions", {"teleport"}}}})}});
    REQUIRE(UnknownAction.Contains("error"));
    CHECK(UnknownAction["error"]["message"].AsString()->find("interact") != std::string::npos);
    const core::Json BadObserve = Call("sim_step", {{"frames", 10}, {"observe", {{"score", true}}}});
    CHECK(BadObserve.Contains("error"));
    CHECK(Engine.GetStats().FramesExecuted == FramesBefore);

    // Jump by action name and walk, observing the result in the same call.
    const core::Json Step = Call(
        "sim_step",
        {
            {"frames", 120},
            {"inputs",
             core::Json::MakeArray({
                 {{"repeat", 5}},
                 {{"actions", {"jump"}}},
                 {{"repeat", 24}},
                 {{"move_axis", {-1.0f, 0.0f}}, {"repeat", 90}},
             })},
            {"observe",
             {
                 {"game", true},
                 {"input", true},
                 {"entities", {Engine.GetWorld().GetUuid(Player).ToString(), "00000000-0000-4000-8000-00000000dead"}},
                 {"subsystems", {"physics"}},
             }},
        }
    );
    REQUIRE(Step.Contains("result"));
    const core::Json& Result = Step["result"];
    CHECK(Result["frames_executed"].AsU64().value_or(0) == 120ULL);
    CHECK(Result["resolved_inputs"]["actions"]["jump"] == "Default");

    const core::Json& Observed = Result["observe"];
    REQUIRE(Observed["game"]["state"]["runners"].Size() >= 1u);
    CHECK(Observed["game"]["state"]["runners"][0]["name"] == "PlayerMannequin");
    CHECK(Observed["input"]["active_context"] == "Default");
    REQUIRE(Observed["entities"].Size() == 2u);
    CHECK(Observed["entities"][0]["name"] == "PlayerMannequin");
    CHECK(Observed["entities"][0].Contains("world"));
    CHECK(Observed["entities"][1].Contains("error"));
    CHECK(Observed["subsystems"].Contains("physics"));
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(Player)->Position.DistanceSquaredTo(StartPosition) > 1.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
