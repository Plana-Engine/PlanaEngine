#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>

#include "PlayerInputGameModule.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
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
        const nlohmann::json Response = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "subsystem_inspect"},
            {"params", {{"subsystem", Subsystem}}},
        });
        REQUIRE(Response.contains("result"));
    }

    // 2. Multi-domain tuning_inspect & tuning_patch + transactional rollback.
    const nlohmann::json AllTuning = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tuning_inspect"},
        {"params", {{"domain", "all"}}},
    });
    REQUIRE(AllTuning.contains("result"));
    CHECK(AllTuning["result"].contains("ragdoll"));
    CHECK(AllTuning["result"].contains("character"));
    CHECK(AllTuning["result"].contains("camera"));
    CHECK(AllTuning["result"].contains("surface_materials"));
    CHECK(AllTuning["result"].contains("input_actions"));

    const nlohmann::json BadCharacterPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tuning_patch"},
        {"params", {{"domain", "character"}, {"patch", {{"max_slope_angle_deg", 5.0f}}}}},
    });
    CHECK(BadCharacterPatch.contains("error"));

    const nlohmann::json GoodCharacterPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "tuning_patch"},
        {"params", {{"domain", "character"}, {"patch", {{"max_slope_angle_deg", 46.0f}}}}},
    });
    REQUIRE(GoodCharacterPatch.contains("result"));
    CHECK(
        Engine.GetPhysicsWorld().GetCharacterTuning().GetProfile("default").MaxSlopeAngleDeg.Value ==
        Catch::Approx(46.0f)
    );

    // A patch holds fields only: the file format, fields next to 'patch', an unknown profile and a profile on a
    // domain without profiles are refused.
    for (const nlohmann::json& RefusedParams : {
             nlohmann::json{{"domain", "character"}, {"max_slope_angle_deg", 47.0f}},
             nlohmann::json{
                 {"domain", "character"},
                 {"patch", {{"profiles", {{"default", nlohmann::json::object()}}}}}
             },
             nlohmann::json{{"domain", "character"}, {"patch", {{"max_slope_angle_deg", 47.0f}}}, {"profile", "tank"}},
             nlohmann::json{
                 {"domain", "surface_materials"},
                 {"patch", nlohmann::json::object()},
                 {"profile", "default"}
             },
         }) {
        const nlohmann::json Refused = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 6},
            {"method", "tuning_patch"},
            {"params", RefusedParams},
        });
        INFO(RefusedParams.dump());
        CHECK(Refused.contains("error"));
    }
    // Domains without profiles take their fields the same way.
    for (const nlohmann::json& AcceptedParams : {
             nlohmann::json{{"domain", "surface_materials"}, {"patch", {{"Ice", {{"friction", 0.05f}}}}}},
             nlohmann::json{{"domain", "input_actions"}, {"patch", {{"default_context", "Default"}}}},
         }) {
        const nlohmann::json Accepted = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 7},
            {"method", "tuning_patch"},
            {"params", AcceptedParams},
        });
        INFO(AcceptedParams.dump());
        CHECK(Accepted.contains("result"));
    }
    CHECK(
        Engine.GetPhysicsWorld().GetCharacterTuning().GetProfile("default").MaxSlopeAngleDeg.Value ==
        Catch::Approx(46.0f)
    );

    // 3. Scripted sim_step with 'repeat': the player walks forward after a short wait.
    const world::EntityId Hero = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().TryGet<world::TransformComponent>(Hero)->Position;
    const nlohmann::json StepResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 5},
        {"method", "sim_step"},
        {"params",
         {
             {"frames", 120},
             {"inputs",
              nlohmann::json::array({
                  {{"repeat", 30}},
                  {{"move_axis", {0.0f, 1.0f}}, {"repeat", 90}},
              })},
         }},
    });
    REQUIRE(StepResponse.contains("result"));
    CHECK(StepResponse["result"]["frames_executed"].get<u64>() == 120ULL);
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
    agent::AgentDispatcher Dispatcher(Engine);

    const auto Call = [&Dispatcher](const char* Method, nlohmann::json Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", std::move(Params)},
        });
    };

    // Game-rule state is visible before playing.
    const nlohmann::json Game = Call("subsystem_inspect", {{"subsystem", "game"}});
    REQUIRE(Game.contains("result"));
    CHECK(Game["result"]["active"] == "third_person_sample");
    REQUIRE(Game["result"]["state"]["runners"].size() >= 1u);
    CHECK(Game["result"]["state"]["runners"][0]["finished"] == false);
    CHECK(Engine.Inspect()["game_module"]["state"]["runners"].size() >= 1u);

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().TryGet<world::TransformComponent>(Player)->Position;
    const u64 FramesBefore = Engine.GetStats().FramesExecuted;

    // Bad requests fail before any frame runs.
    const nlohmann::json UnknownAction =
        Call("sim_step", {{"frames", 10}, {"inputs", nlohmann::json::array({{{"actions", {"teleport"}}}})}});
    REQUIRE(UnknownAction.contains("error"));
    CHECK(UnknownAction["error"]["message"].get<std::string>().find("interact") != std::string::npos);
    const nlohmann::json BadObserve = Call("sim_step", {{"frames", 10}, {"observe", {{"score", true}}}});
    CHECK(BadObserve.contains("error"));
    CHECK(Engine.GetStats().FramesExecuted == FramesBefore);

    // Jump by action name and walk, observing the result in the same call.
    const nlohmann::json Step = Call(
        "sim_step",
        {
            {"frames", 120},
            {"inputs",
             nlohmann::json::array({
                 {{"repeat", 5}},
                 {{"actions", {"jump"}}},
                 {{"repeat", 24}},
                 {{"move_axis", {-1.0f, 0.0f}}, {"repeat", 90}},
             })},
            {"observe",
             {
                 {"game", true},
                 {"input", true},
                 {"entities", {"PlayerMannequin", "NoSuchEntity"}},
                 {"subsystems", {"physics"}},
             }},
        }
    );
    REQUIRE(Step.contains("result"));
    const nlohmann::json& Result = Step["result"];
    CHECK(Result["frames_executed"].get<u64>() == 120ULL);
    CHECK(Result["resolved_inputs"]["actions"]["jump"] == "Default");

    const nlohmann::json& Observed = Result["observe"];
    REQUIRE(Observed["game"]["state"]["runners"].size() >= 1u);
    CHECK(Observed["game"]["state"]["runners"][0]["name"] == "PlayerMannequin");
    CHECK(Observed["input"]["active_context"] == "Default");
    REQUIRE(Observed["entities"].size() == 2u);
    CHECK(Observed["entities"][0]["name"] == "PlayerMannequin");
    CHECK(Observed["entities"][0].contains("world"));
    CHECK(Observed["entities"][1].contains("error"));
    CHECK(Observed["subsystems"].contains("physics"));
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(Player)->Position.DistanceSquaredTo(StartPosition) > 1.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
