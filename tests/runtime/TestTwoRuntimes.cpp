// Two Runtimes in one process (AGENTS.md rule `no-singletons`): the multiplayer loopback tests run a server and its
// clients as separate Runtimes in one test process, so nothing a Runtime owns may live in a global. Each case runs
// two Runtimes side by side, stepping them in turn, and checks each one ends exactly where the same Runtime ends when
// it runs alone. A failure means some state is shared between instances: the JSON Patch names the first value that
// differs.

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "PlayerInputGameModule.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestSimulationFingerprint.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

constexpr u64 FrameCount = 90;

enum class SampleGame : u8 {
    None,
    FirstPerson,
    ThirdPerson,
};

struct InstanceSetup {
    std::string_view InstanceName;
    std::string_view ScenePath;
    SampleGame Game = SampleGame::None;
    u64 RandomSeed = 0;
    // Mirrors the input script left/right so two instances of one scene do not move the same way.
    bool MirrorInput = false;
};

// Looks around, jumps, fires and runs forward so input, physics, character, animation and the game module all run.
[[nodiscard]] std::vector<platform::InputFrame> BuildInputScript(bool Mirror) {
    const f32 LookSign = Mirror ? -1.0f : 1.0f;
    std::vector<platform::InputFrame> Script(FrameCount);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;
        if (Index < 30u) {
            Frame.LookDelta = core::Vec2{0.6f * LookSign, -0.1f};
            if (Index == 10u) {
                Frame.SetKeyDown(platform::KeyCode::Space, true);
            }
        } else if (Index == 35u || Index == 45u) {
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, true);
        } else if (Index >= 55u) {
            Frame.SetKeyDown(platform::KeyCode::KeyW, true);
            Frame.SetKeyDown(Mirror ? platform::KeyCode::KeyA : platform::KeyCode::KeyD, true);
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
            return std::make_unique<plana::test::PlayerInputGameModule>();
    }
    return nullptr;
}

// One Runtime with its game module and queued input script.
struct Instance {
    std::unique_ptr<gameplay::IGameModule> Module;
    std::unique_ptr<runtime::Runtime> Engine;
};

[[nodiscard]] Instance StartInstance(const InstanceSetup& Setup) {
    Instance Result;
    Result.Module = MakeModule(Setup.Game);
    runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig(Setup.InstanceName, Setup.ScenePath);
    Config.RandomSeed = Setup.RandomSeed;
    Config.WorkerThreads = 2;
    Config.GameModule = Result.Module.get();
    Result.Engine = std::make_unique<runtime::Runtime>();
    REQUIRE(Result.Engine->Initialize(Config));
    for (const platform::InputFrame& Frame : BuildInputScript(Setup.MirrorInput)) {
        Result.Engine->GetPlatform().InjectInput(Frame);
    }
    return Result;
}

[[nodiscard]] std::string FinishInstance(Instance& Target) {
    std::string Fingerprint = test::FingerprintSimulationState(*Target.Engine);
    Target.Engine->Shutdown();
    Target.Engine.reset();
    return Fingerprint;
}

[[nodiscard]] std::string RunAlone(const InstanceSetup& Setup) {
    Instance Solo = StartInstance(Setup);
    for (u64 FrameIndex = 0; FrameIndex < FrameCount; ++FrameIndex) {
        REQUIRE(Solo.Engine->StepFrame());
    }
    return FinishInstance(Solo);
}

// Both instances live at once and step in turn, one frame each, the way a loopback server and client would.
void CheckSideBySideMatchesAlone(const InstanceSetup& First, const InstanceSetup& Second) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const std::string FirstAlone = RunAlone(First);
    const std::string SecondAlone = RunAlone(Second);

    Instance FirstInstance = StartInstance(First);
    Instance SecondInstance = StartInstance(Second);
    for (u64 FrameIndex = 0; FrameIndex < FrameCount; ++FrameIndex) {
        REQUIRE(FirstInstance.Engine->StepFrame());
        REQUIRE(SecondInstance.Engine->StepFrame());
    }
    // Shut the first one down while the second is still alive, then check the second still matches.
    const std::string FirstSideBySide = FinishInstance(FirstInstance);
    const std::string SecondSideBySide = FinishInstance(SecondInstance);

    test::CheckFingerprintsEqual(FirstAlone, FirstSideBySide, "first Runtime: alone -> side by side");
    test::CheckFingerprintsEqual(SecondAlone, SecondSideBySide, "second Runtime: alone -> side by side");
}

}  // namespace

TEST_CASE("Two Runtimes of one scene in one process do not share state", "[runtime][determinism][slow]") {
    CheckSideBySideMatchesAlone(
        {.InstanceName = "plana-two-runtimes-a",
         .ScenePath = "game://scenes/third_person_sample.scene.json",
         .Game = SampleGame::ThirdPerson,
         .RandomSeed = 0x504C414E415F3241ULL},
        {.InstanceName = "plana-two-runtimes-b",
         .ScenePath = "game://scenes/third_person_sample.scene.json",
         .Game = SampleGame::ThirdPerson,
         .RandomSeed = 0x504C414E415F3242ULL,
         .MirrorInput = true}
    );
}

TEST_CASE("Two Runtimes of different games in one process do not share state", "[runtime][determinism]") {
    CheckSideBySideMatchesAlone(
        {.InstanceName = "plana-two-runtimes-fps",
         .ScenePath = "game://scenes/first_person_sample.scene.json",
         .Game = SampleGame::FirstPerson,
         .RandomSeed = 0x504C414E415F3246ULL},
        {.InstanceName = "plana-two-runtimes-humanoid",
         .ScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json",
         .RandomSeed = 0x504C414E415F3248ULL,
         .MirrorInput = true}
    );
}
