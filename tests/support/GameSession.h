#pragma once

#include <catch2/catch_test_macros.hpp>
#include <string_view>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"

namespace plana::test {

enum class SessionStart : u8 {
    PlayerJoined,  // After the first tick: the player has its character.
    BeforeFirstTick,  // Nothing simulated yet, for tests that count or record every tick.
};

[[nodiscard]] inline runtime::RuntimeConfig MakeGameSessionConfig(
    std::string_view InstanceName,
    std::string_view ScenePath
) {
    runtime::RuntimeConfig Config = MakeHeadlessConfig(InstanceName, ScenePath);
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    return Config;
}

// A game that a test runs and drives with the commands agents use. Without a SaveDirectory it saves to a folder of its
// own.
template <typename ModuleType>
class GameSession {
public:
    explicit GameSession(runtime::RuntimeConfig Config, SessionStart Start = SessionStart::PlayerJoined) {
        if (Config.SaveDirectory.empty()) {
            Config.SaveDirectory = Saves.Path.string();
        }
        Initialized = Engine.Initialize(Config, &Module).has_value();
        if (Initialized && Start == SessionStart::PlayerJoined) {
            StepJoinTick(Engine);
        }
    }
    ~GameSession() {
        Engine.Shutdown();
    }
    GameSession(const GameSession&) = delete;
    GameSession& operator=(const GameSession&) = delete;

    // The result of a command. One that fails ends the test here and shows why.
    core::Json Call(std::string_view Method, const core::Json& Params) {
        INFO(Method << " " << core::ToCompactJsonText(Params));
        REQUIRE(Initialized);
        core::Result<core::Json> Called = Dispatcher.InvokeMethod(Method, Params);
        INFO("failed: " << (Called ? std::string_view{} : std::string_view{Called.error().Message}));
        REQUIRE(Called);
        return *std::move(Called);
    }

    void Step(i32 Frames) {
        Call("sim_step", {{"frames", Frames}});
    }

    // The same input in every frame.
    void Step(i32 Frames, const core::Json& HeldInput) {
        core::Json Held = HeldInput;
        Held["repeat"] = Frames;
        StepWithInputs(Frames, core::Json::MakeArray({std::move(Held)}));
    }

    // One input for each frame, in order.
    void StepWithInputs(i32 Frames, const core::Json& Inputs) {
        Call("sim_step", {{"frames", Frames}, {"inputs", Inputs}});
    }

private:
    ScopedConsoleSilence Quiet;
    ScopedTemporaryDirectory Saves{"plana_game_session"};

public:
    ModuleType Module;
    runtime::Runtime Engine;
    bool Initialized = false;

private:
    agent::EditorCommandRegistry Commands{Engine};
    agent::AgentDispatcher Dispatcher{Commands, "test"};
};

}  // namespace plana::test
