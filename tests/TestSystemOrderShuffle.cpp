// Systems that After/Before leave unordered against each other must not depend on the order they happen to run in.
// Each case plays the same scripted input with the registration-order schedule and with seeded shuffles of the
// unordered systems (SystemScheduler::SetTieOrderSeed), and checks every run ends in the same simulation state. A
// failure means a system needs an After/Before it does not declare; the JSON Patch names the first state that
// differs.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestSimulationFingerprint.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SystemScheduler.h"

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

constexpr u64 FrameCount = 120;
constexpr std::array<u64, 2> ShuffleSeeds = {0x5EED0001ULL, 0x5EED0002ULL};

enum class SampleGame : u8 {
    None,
    FirstPerson,
    ThirdPerson,
};

struct ShuffleCase {
    std::string_view ScenePath;
    SampleGame Game = SampleGame::None;
};

// Looks around, jumps, fires, presses interact and runs forward so input, physics, character, animation and the
// game module all run.
[[nodiscard]] std::vector<platform::InputFrame> BuildInputScript() {
    std::vector<platform::InputFrame> Script(FrameCount);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;
        if (Index < 35u) {
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Index == 10u) {
                Frame.SetButtonDown(platform::InputButton::Jump, true);
            }
        } else if (Index == 40u || Index == 50u) {
            Frame.SetButtonDown(platform::InputButton::PrimaryAction, true);
        } else if (Index == 45u) {
            Frame.SetButtonDown(platform::InputButton::Interact, true);
        } else if (Index >= 65u) {
            Frame.RightTrigger = 1.0f;
            Frame.SetButtonDown(platform::InputButton::MoveForward, true);
        }
    }
    return Script;
}

[[nodiscard]] std::unique_ptr<gameplay::IGameModule> MakeModule(SampleGame Game) {
    switch (Game) {
        case SampleGame::FirstPerson:
            return std::make_unique<games::first_person_sample::FirstPersonSampleModule>();
        case SampleGame::ThirdPerson:
            return std::make_unique<games::third_person_sample::ThirdPersonSampleModule>();
        case SampleGame::None:
            break;
    }
    return nullptr;
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig(std::string_view ScenePath, gameplay::IGameModule* Module) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-system-order-shuffle";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = std::string(ScenePath);
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.RandomSeed = 0x504C414E415F5348ULL;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 4;
    Config.EnableHotReload = false;
    Config.GameModule = Module;
    return Config;
}

// Plays the script with the given tie-order seed (std::nullopt = registration order) and returns the end state.
[[nodiscard]] std::string RunWithSeed(const ShuffleCase& Case, std::optional<u64> Seed) {
    const std::vector<platform::InputFrame> Script = BuildInputScript();
    const std::unique_ptr<gameplay::IGameModule> Module = MakeModule(Case.Game);
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig(Case.ScenePath, Module.get())));
    Engine.GetSystems().SetTieOrderSeed(Seed);
    for (const platform::InputFrame& Frame : Script) {
        Engine.GetPlatform().InjectInput(Frame);
    }
    for (u64 FrameIndex = 0; FrameIndex < FrameCount; ++FrameIndex) {
        REQUIRE(Engine.StepFrame());
    }
    std::string Fingerprint = test::FingerprintSimulationState(Engine);
    Engine.Shutdown();
    return Fingerprint;
}

void CheckOrderIndependent(const ShuffleCase& Case) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const std::string Reference = RunWithSeed(Case, std::nullopt);
    for (const u64 Seed : ShuffleSeeds) {
        test::CheckFingerprintsEqual(Reference, RunWithSeed(Case, Seed), "registration order -> shuffled order");
    }
}

}  // namespace

TEST_CASE("Shuffled system order: the scheduler really reorders unordered systems", "[world][scheduler][determinism]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const std::unique_ptr<gameplay::IGameModule> Module = MakeModule(SampleGame::ThirdPerson);
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig("game://scenes/third_person_sample.scene.json", Module.get())));
    world::SystemScheduler& Systems = Engine.GetSystems();
    std::string Error;
    REQUIRE(Systems.Build(Error));
    std::vector<std::vector<std::string>> Registered;
    Registered.reserve(static_cast<usize>(world::SystemStage::Count));
    for (usize Stage = 0; Stage < static_cast<usize>(world::SystemStage::Count); ++Stage) {
        Registered.push_back(Systems.GetStageOrder(static_cast<world::SystemStage>(Stage)));
    }

    // With this many systems at least one stage must come out in another order, or the shuffle checks nothing.
    bool AnyStageReordered = false;
    for (const u64 Seed : ShuffleSeeds) {
        Systems.SetTieOrderSeed(Seed);
        REQUIRE(Systems.Build(Error));
        for (usize Stage = 0; Stage < Registered.size(); ++Stage) {
            AnyStageReordered =
                AnyStageReordered || Systems.GetStageOrder(static_cast<world::SystemStage>(Stage)) != Registered[Stage];
        }
    }
    CHECK(AnyStageReordered);
    Engine.Shutdown();
}

// One test case per scene so CTest runs them in parallel.
TEST_CASE("Shuffled system order ends in the same state: third person sample", "[world][scheduler][determinism]") {
    CheckOrderIndependent(
        {.ScenePath = "game://scenes/third_person_sample.scene.json", .Game = SampleGame::ThirdPerson}
    );
}

TEST_CASE("Shuffled system order ends in the same state: first person sample", "[world][scheduler][determinism]") {
    CheckOrderIndependent(
        {.ScenePath = "game://scenes/first_person_sample.scene.json", .Game = SampleGame::FirstPerson}
    );
}

TEST_CASE("Shuffled system order ends in the same state: humanoid showcase", "[world][scheduler][determinism]") {
    CheckOrderIndependent({.ScenePath = PLANA_TEST_SCENE_DIR "/m5_humanoid_showcase.scene.json"});
}
