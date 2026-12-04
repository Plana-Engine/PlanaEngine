#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

// Holds "forward" and presses jump on every other tick, so a fresh press is always inside the jump buffer when the
// character lands (a held button is only one press).
[[nodiscard]] nlohmann::json BuildForwardHopInputs(int Ticks) {
    nlohmann::json Inputs = nlohmann::json::array();
    for (int Tick = 0; Tick < Ticks; ++Tick) {
        nlohmann::json Frame = {{"move_axis", {0.0f, 1.0f}}};
        if (Tick % 2 == 0) {
            Frame["actions"] = {"jump"};
        }
        Inputs.push_back(std::move(Frame));
    }
    return Inputs;
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(plana::gameplay::IGameModule& Module) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-third-person-sample";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    return Config;
}

}  // namespace

TEST_CASE("Third Person Sample: an agent hops up the riser course to the goal", "[game_project][third_person_sample]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    agent::AgentDispatcher Dispatcher(Engine);

    const auto Call = [&Dispatcher](const char* Method, nlohmann::json Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", std::move(Params)},
        });
    };

    // Before playing: the player stands at the start and has not finished.
    const nlohmann::json Start = Call("subsystem.inspect", {{"subsystem", "game"}});
    REQUIRE(Start.contains("result"));
    CHECK(Start["result"]["active"] == "ThirdPersonSample");
    const nlohmann::json& StartState = Start["result"]["state"];
    REQUIRE(StartState["runners"].size() == 1u);
    CHECK(StartState["runners"][0]["name"] == "PlayerMannequin");
    CHECK(StartState["runners"][0]["player_controlled"] == true);
    CHECK(StartState["runners"][0]["finished"] == false);
    CHECK(StartState["runners"][0]["finished_sim_tick"].is_null());
    REQUIRE(StartState["goals"].size() == 1u);
    CHECK(StartState["goals"][0] == "CourseGoal");

    // Settle on the ground, then walk forward (+Z) while jumping up four 0.6 m risers.
    const nlohmann::json Settle = Call("sim.step", {{"frames", 30}});
    REQUIRE(Settle.contains("result"));

    constexpr int HopTicks = 900;  // 15 s at the 1.6 m/s walk
    const nlohmann::json Hop = Call(
        "sim.step",
        {
            {"frames", HopTicks},
            {"inputs", BuildForwardHopInputs(HopTicks)},
            {"observe", {{"game", true}}},
        }
    );
    REQUIRE(Hop.contains("result"));
    const nlohmann::json& Game = Hop["result"]["observe"]["game"]["state"];
    INFO("game state after hopping: " << Game.dump());
    REQUIRE(Game["runners"].size() == 1u);
    const nlohmann::json& Runner = Game["runners"][0];
    CHECK(Runner["finished"] == true);
    CHECK(Runner["finished_goal"] == "CourseGoal");
    CHECK(Runner["finished_sim_tick"].is_number_unsigned());
    // Moving forward with the yaw-0 camera means +Z; the player ended past the first riser.
    CHECK(Runner["position"][2].get<double>() > 4.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Third Person Sample: each runner keeps its own course result", "[game_project][third_person_sample]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    world::World& World = Engine.GetWorld();

    // A second runner (not player-controlled) waits at the start next to the player.
    const world::EntityId Player = World.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const world::EntityId Rival = World.CreateEntity("RivalRunner");
    World.AddOrReplace<world::TransformComponent>(Rival).Position = core::WorldPosition64{2.0, 0.0, 0.0};
    World.AddOrReplace<physics::CharacterControllerComponent>(Rival).PlayerControlled = false;
    World.AddOrReplace<games::third_person_sample::CourseRunnerComponent>(Rival);
    REQUIRE(Engine.StepFrames(5) == 5);

    // Moves the player like game code does: the Transform and the physics character together (a Transform left
    // behind would read as an ECS teleport back on the next physics sync).
    const auto MovePlayer = [&World, &Engine, Player](const core::WorldPosition64& Position) {
        const core::Quat Upright{1.0f, 0.0f, 0.0f, 0.0f};
        auto* Transform = World.TryGet<world::TransformComponent>(Player);
        REQUIRE(Transform != nullptr);
        Transform->Position = Position;
        Transform->Rotation = Upright;
        Engine.GetPhysics().TeleportCharacter(Player, Position, Upright);
    };

    // Put only the player on the goal platform (top 2.4 m, centered at z = 12 m).
    MovePlayer(core::WorldPosition64{0.0, 2.45, 12.0});
    REQUIRE(Engine.StepFrames(5) == 5);

    const auto* PlayerRunner = World.TryGet<games::third_person_sample::CourseRunnerComponent>(Player);
    const auto* RivalRunner = World.TryGet<games::third_person_sample::CourseRunnerComponent>(Rival);
    REQUIRE(PlayerRunner != nullptr);
    REQUIRE(RivalRunner != nullptr);
    CHECK(PlayerRunner->Finished);
    CHECK(PlayerRunner->FinishedGoal.Id == World.GetUuid(World.FindEntityByName("CourseGoal")));
    CHECK_FALSE(RivalRunner->Finished);

    // The result is kept: leaving the goal does not clear it, and the first finishing tick stays.
    const u64 FinishedTick = PlayerRunner->FinishedSimTick;
    MovePlayer(core::WorldPosition64{0.0, 0.0, 0.0});
    REQUIRE(Engine.StepFrames(5) == 5);
    CHECK(PlayerRunner->Finished);
    CHECK(PlayerRunner->FinishedSimTick == FinishedTick);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
