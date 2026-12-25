#include <catch2/catch_test_macros.hpp>

#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

void SendQuit(runtime::Runtime& Engine) {
    REQUIRE(Engine.SendRecordedRequest("GameQuitRequest", core::Json::MakeObject()));
}

}  // namespace

TEST_CASE("A game that asks to quit ends the program after the frame", "[runtime][game_quit]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-game-quit")));
    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK_FALSE(Engine.GetPlatform().ShouldQuit());
    SendQuit(Engine);
    CHECK(test::ValueOf(Engine.StepFrame()) == runtime::FrameEnd::Quit);
    CHECK(Engine.GetPlatform().ShouldQuit());
    Engine.Shutdown();
}

TEST_CASE("In the Editor a game that asks to quit only stops play", "[runtime][game_quit]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-quit-editor");
    Config.GameQuit = runtime::GameQuitMode::StopPlay;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(3) == 3u);
    REQUIRE(Engine.HasPlayStarted());
    SendQuit(Engine);
    CHECK(test::ValueOf(Engine.StepFrame()) == runtime::FrameEnd::Continue);
    CHECK_FALSE(Engine.HasPlayStarted());
    CHECK(Engine.IsSimulationPaused());
    CHECK_FALSE(Engine.GetPlatform().ShouldQuit());
    Engine.Shutdown();
}

TEST_CASE("A replay goes past the point where the game asked to quit", "[runtime][game_quit][replay]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-game-quit-replay")));
    REQUIRE(Engine.StepFrames(5) == 5u);
    SendQuit(Engine);
    CHECK(test::ValueOf(Engine.StepFrame()) == runtime::FrameEnd::Quit);
    core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);

    runtime::Runtime Watcher;
    REQUIRE(Watcher.Initialize(test::MakeHeadlessConfig("plana-game-quit-watch")));
    REQUIRE(Watcher.StartReplay(*Recording, -1.0));
    for (u32 Frame = 0; Frame < 100 && Watcher.IsReplayActive(); ++Frame) {
        REQUIRE(Watcher.StepFrame());
    }
    CHECK(Watcher.InspectReplay()["phase"] == "finished");
    CHECK_FALSE(Watcher.GetPlatform().ShouldQuit());
    Watcher.Shutdown();
    Engine.Shutdown();
}
