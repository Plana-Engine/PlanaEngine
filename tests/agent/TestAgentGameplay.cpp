#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "PlayerInputGameModule.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("AgentDispatcher multi-domain live tuning, repeat inputs, and subsystem inspect", "[agent][tuning]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config =
        plana::test::MakeHeadlessConfig("plana-agent-tuning", "game://scenes/humanoid_showcase.scene.json");
    REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    for (const char* Subsystem : {"physics", "anim", "input", "camera_rig"}) {
        const core::Json Response = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "engine_state"},
            {"params", {{"Subsystem", Subsystem}}},
        });
        REQUIRE(Response.Contains("result"));
    }

    const core::Json AllTuning = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "world_query"},
        {"params", {{"IncludeResources", true}, {"Limit", 0}}},
    });
    REQUIRE(AllTuning.Contains("result"));
    CHECK(AllTuning["result"]["Resources"].Contains("animation"));
    CHECK(AllTuning["result"]["Resources"].Contains("surface_materials"));
    CHECK(AllTuning["result"]["Resources"].Contains("input_bindings"));

    const core::Json BadPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tuning_patch"},
        {"params", {{"Domain", "animation"}, {"Patch", {{"LodHalfRateDistanceM", 0.5f}}}}},
    });
    CHECK(BadPatch.Contains("error"));

    const core::Json GoodPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "tuning_patch"},
        {"params", {{"Domain", "animation"}, {"Patch", {{"LodHalfRateDistanceM", 46.0f}}}}},
    });
    REQUIRE(GoodPatch.Contains("result"));
    CHECK(Engine.GetWorld().GetTuning<anim::AnimationTuningParams>().LodHalfRateDistanceM == Catch::Approx(46.0f));

    for (const core::Json& RefusedParams : {
             core::Json{{"Domain", "animation"}, {"LodHalfRateDistanceM", 47.0f}},
             core::Json{{"Domain", "animation"}, {"Patch", {{"Values", {{"LodHalfRateDistanceM", 47.0f}}}}}},
             core::Json{{"Domain", "surface_materials"}, {"Patch", core::Json::MakeObject()}, {"Profile", "default"}},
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
    for (const core::Json& AcceptedParams : {
             core::Json{{"Domain", "surface_materials"}, {"Patch", {{"Ice.Friction", 0.05f}}}},
             core::Json{{"Domain", "input_bindings"}, {"Patch", {{"Gamepad", {{"RadialDeadzone", 0.15f}}}}}},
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
    CHECK(Engine.GetWorld().GetTuning<anim::AnimationTuningParams>().LodHalfRateDistanceM == Catch::Approx(46.0f));

    const world::EntityId Hero = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().Get<world::TransformComponent>(Hero).Position;
    const core::Json StepResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 5},
        {"method", "sim_step"},
        {"params",
         {
             {"Frames", 120},
             {"Inputs",
              core::Json::MakeArray({
                  {{"Repeat", 30}},
                  {{"MoveAxis", {0.0f, 1.0f}}, {"Repeat", 90}},
              })},
         }},
    });
    REQUIRE(StepResponse.Contains("result"));
    CHECK(StepResponse["result"]["FramesExecuted"] == 120ULL);
    CHECK(Engine.GetWorld().Get<world::TransformComponent>(Hero).Position.DistanceSquaredTo(StartPosition) > 1.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("AgentDispatcher AI direct gameplay: action-name inputs, game query, step + observe", "[agent]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config =
        plana::test::MakeHeadlessConfig("plana-agent-direct-play", "game://scenes/third_person_sample.scene.json");

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    test::StepJoinTick(Engine);
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    const auto Call = [&Dispatcher](const char* Method, core::Json Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", std::move(Params)},
        });
    };

    const core::Json Game = Call("engine_state", {{"Subsystem", "game"}});
    REQUIRE(Game.Contains("result"));
    CHECK(Game["result"]["Active"] == "third_person_sample");

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().Get<world::TransformComponent>(Player).Position;
    const u64 FramesBefore = Engine.GetStats().FramesExecuted;

    const core::Json UnknownAction =
        Call("sim_step", {{"Frames", 10}, {"Inputs", core::Json::MakeArray({{{"Actions", {"teleport"}}}})}});
    REQUIRE(UnknownAction.Contains("error"));
    CHECK(UnknownAction["error"]["message"].AsString()->find("sprint") != std::string::npos);
    const core::Json BadObserve = Call("sim_step", {{"Frames", 10}, {"Observe", {{"Score", true}}}});
    CHECK(BadObserve.Contains("error"));
    CHECK(Engine.GetStats().FramesExecuted == FramesBefore);

    const core::Json Step = Call(
        "sim_step",
        {
            {"Frames", 120},
            {"Inputs",
             core::Json::MakeArray({
                 {{"Repeat", 5}},
                 {{"Actions", {"jump"}}},
                 {{"Repeat", 24}},
                 {{"MoveAxis", {-1.0f, 0.0f}}, {"Repeat", 90}},
             })},
            {"Observe",
             {
                 {"Query", {{"WithComponents", {"CharacterController"}}}},
                 {"Input", true},
                 {"Entities", {Engine.GetWorld().GetUuid(Player).ToString(), "00000000-0000-4000-8000-00000000dead"}},
                 {"EngineState", {"physics"}},
             }},
        }
    );
    REQUIRE(Step.Contains("result"));
    const core::Json& Result = Step["result"];
    CHECK(Result["FramesExecuted"] == 120ULL);
    CHECK(Result["ResolvedInputs"]["Actions"]["jump"] == "Default");

    const core::Json& Observed = Result["Observe"];
    REQUIRE(Observed["Query"]["Entities"].Size() >= 1u);
    CHECK(Observed["Query"]["Entities"][0]["Name"] == "PlayerMannequin");
    CHECK(Observed["Input"]["ActiveContext"] == "Default");
    REQUIRE(Observed["Entities"].Size() == 2u);
    CHECK(Observed["Entities"][0]["Name"] == "PlayerMannequin");
    CHECK(Observed["Entities"][1].Contains("Error"));
    CHECK(Observed["EngineState"].Contains("physics"));
    CHECK(Engine.GetWorld().Get<world::TransformComponent>(Player).Position.DistanceSquaredTo(StartPosition) > 1.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
