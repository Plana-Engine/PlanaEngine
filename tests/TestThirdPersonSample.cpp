#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/runtime/Runtime.h"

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

}  // namespace

TEST_CASE("Third Person Sample: an agent hops up the riser course to the goal", "[game_project][third_person_sample]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-third-person-sample";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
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

    // Before playing: the player stands at the start and the goal is not reached.
    const nlohmann::json Start = Call("subsystem.inspect", {{"subsystem", "game"}});
    REQUIRE(Start.contains("result"));
    CHECK(Start["result"]["active"] == "ThirdPersonSample");
    const nlohmann::json& StartState = Start["result"]["state"];
    REQUIRE(StartState["player"].is_object());
    CHECK(StartState["player"]["name"] == "PlayerMannequin");
    REQUIRE(StartState["goals"].size() == 1u);
    CHECK(StartState["goals"][0]["reached"] == false);
    CHECK(StartState["course_finished"] == false);

    // Settle on the ground, then walk forward (+Z) while jumping up four 0.6 m risers.
    const nlohmann::json Settle = Call("sim.step", {{"frames", 30}});
    REQUIRE(Settle.contains("result"));

    constexpr int HopTicks = 600;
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
    REQUIRE(Game["goals"].size() == 1u);
    CHECK(Game["goals"][0]["reached"] == true);
    CHECK(Game["course_finished"] == true);
    // Moving forward with yaw-0 camera means +Z; the player ended past the first riser.
    CHECK(Game["player"]["position"][2].get<double>() > 4.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
