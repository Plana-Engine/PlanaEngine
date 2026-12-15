// Fast Restart (Runtime::WriteFastRestart / LoadFastRestart) on the Third Person Sample: the running game, written and
// loaded into a fresh runtime, is the same game and goes on moving.

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeSampleConfig(gameplay::IGameModule& Module) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-third-person-fast-restart";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.EnableHotReload = false;
    Config.GameModule = &Module;
    return Config;
}

// Steps Ticks ticks holding "forward".
void WalkForward(runtime::Runtime& Engine, i32 Ticks) {
    core::Json Inputs = core::Json::MakeArray();
    for (i32 Tick = 0; Tick < Ticks; ++Tick) {
        Inputs.PushBack(core::Json{{"move_axis", {0.0f, 1.0f}}});
    }
    agent::AgentDispatcher Dispatcher(Engine);
    const core::Json Response = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim_step"},
        {"params", {{"frames", Ticks}, {"inputs", std::move(Inputs)}}},
    });
    REQUIRE(Response.Contains("result"));
}

[[nodiscard]] core::DVec3 PlayerPosition(const runtime::Runtime& Engine) {
    const world::World& Source = Engine.GetWorld();
    const world::EntityId Player = Source.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    return Source.Get<world::TransformComponent>(Player).Position.ToDVec3();
}

[[nodiscard]] core::Json ReadSnapshot(runtime::Runtime& Engine, const std::string& Path) {
    REQUIRE(Engine.WriteFastRestart(Path));
    std::string Text;
    REQUIRE(Engine.GetVfs().ReadText(Path, Text));
    return core::Json::Parse(Text).value_or(core::Json());
}

}  // namespace

TEST_CASE(
    "Third Person Sample: a Fast Restart into a fresh runtime keeps every field and the walk goes on",
    "[third_person_sample][game_project]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Folder("plana_third_person_fast_restart");
    const std::string Snapshot = (Folder.Path / "fast_restart.json").string();

    // The player walks forward for a second after settling.
    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Original;
    REQUIRE(Original.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Original);
    WalkForward(Original, 30);
    WalkForward(Original, 60);
    const core::Json Written = ReadSnapshot(Original, Snapshot);

    // A fresh runtime loads it: nothing is dropped, and written again it is the same file, so every saved field
    // (engine state included) came back as it was.
    games::third_person_sample::ThirdPersonSampleModule RestartedModule;
    runtime::Runtime Restarted;
    REQUIRE(Restarted.Initialize(MakeSampleConfig(RestartedModule)));
    const core::Result<std::vector<std::string>> Dropped = Restarted.LoadFastRestart(Snapshot);
    REQUIRE(Dropped);
    CHECK(Dropped->empty());
    CHECK(Restarted.GetStats().SimTicksExecuted == Original.GetStats().SimTicksExecuted);
    const core::Json Rewritten = ReadSnapshot(Restarted, (Folder.Path / "rewritten.json").string());
    CHECK(Rewritten == Written);

    // The next tick, with the same input, moves the restarted player the way the original one moves: physics, the
    // camera and the animation go on from the restored state instead of starting again from rest.
    const core::DVec3 OriginalStart = PlayerPosition(Original);
    const core::DVec3 RestartedStart = PlayerPosition(Restarted);
    WalkForward(Original, 1);
    WalkForward(Restarted, 1);
    const core::DVec3 OriginalStep = PlayerPosition(Original) - OriginalStart;
    const core::DVec3 RestartedStep = PlayerPosition(Restarted) - RestartedStart;
    const f64 OriginalLength = std::sqrt(glm::dot(OriginalStep, OriginalStep));
    const f64 RestartedLength = std::sqrt(glm::dot(RestartedStep, RestartedStep));
    INFO("original step " << OriginalLength << " m, restarted step " << RestartedLength << " m");
    REQUIRE(OriginalLength > 0.01);
    REQUIRE(RestartedLength > 0.5 * OriginalLength);
    // Same direction within about 8 degrees.
    CHECK(glm::dot(OriginalStep, RestartedStep) / (OriginalLength * RestartedLength) > 0.99);

    Restarted.Shutdown();
    Original.Shutdown();
}
