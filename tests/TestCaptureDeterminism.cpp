#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

// M7 Exit criterion: an offscreen capture (`render.capture` -> Runtime::RenderAndCaptureOffscreen) and render
// extraction only read the world. A run that captures every few frames must end in the bit-identical simulation
// state of a run that never captures. Written before the M7 Runtime split so the split is checked against it.
// The stage scene (m8_stage_timeline) also runs its timeline, which keys the camera and moon light.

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
constexpr u64 CaptureEvery = 7;

struct CaptureCase {
    std::string_view ScenePath;
    bool WithThirdPersonSample = false;
};

// Looks around, jumps, presses interact and runs forward so physics, character, animation and (in the third person
// sample) the game module all run while capturing.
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
        } else if (Index == 45u) {
            Frame.SetButtonDown(platform::InputButton::Interact, true);
        } else if (Index >= 65u) {
            Frame.RightTrigger = 1.0f;
            Frame.SetButtonDown(platform::InputButton::MoveForward, true);
        }
    }
    return Script;
}

// Every reflected Inspectable field of every live entity (persistent fields and derived telemetry such as
// velocities and animator state) plus each entity's evaluated model-space pose, which carries the hidden
// animation and SpringBone state. nlohmann prints floats as shortest round-trip text, so equal strings mean
// bit-equal values.
[[nodiscard]] std::string FingerprintSimulationState(const runtime::Runtime& Engine) {
    const world::World& SimWorld = Engine.GetWorld();
    nlohmann::json Entities = nlohmann::json::array();
    for (const world::EntityId Entity : SimWorld.GetAliveEntitiesSorted()) {
        nlohmann::json EntityJson = SimWorld.SerializeEntity(Entity, core::FieldFlags::Inspectable);
        const std::span<const core::Mat4> Pose = Engine.GetAnimation().FindModelSpaceMatrices(Entity);
        if (!Pose.empty()) {
            std::vector<u32> PoseBits(Pose.size() * 16u);
            std::memcpy(PoseBits.data(), Pose.data(), PoseBits.size() * sizeof(u32));
            EntityJson["pose_bits"] = std::move(PoseBits);
        }
        Entities.push_back(std::move(EntityJson));
    }
    return Entities.dump();
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig(std::string_view ScenePath, gameplay::IGameModule* Module) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-capture-determinism";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = std::string(ScenePath);
    Config.Window.Width = 160;
    Config.Window.Height = 120;
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.RandomSeed = 0x504C414E415F4D37ULL;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 4;
    Config.EnableHotReload = false;
    Config.GameModule = Module;
    return Config;
}

// Runs the scripted frames twice, once without and once with captures, and checks both runs end in the same
// simulation state.
void CheckCaptureLeavesSimulationIdentical(const CaptureCase& Case) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::vector<platform::InputFrame> Script = BuildInputScript();

    // Runs the scripted frames; with Capture set, also captures after every CaptureEvery-th frame.
    const auto Run = [&](bool Capture, std::string& OutFingerprint) {
        std::unique_ptr<games::third_person_sample::ThirdPersonSampleModule> Module;
        if (Case.WithThirdPersonSample) {
            Module = std::make_unique<games::third_person_sample::ThirdPersonSampleModule>();
        }
        runtime::Runtime Engine;
        if (!Engine.Initialize(MakeConfig(Case.ScenePath, Module.get()))) {
            return false;
        }
        for (const platform::InputFrame& Frame : Script) {
            Engine.GetPlatform().InjectInput(Frame);
        }
        u64 Captures = 0;
        for (u64 FrameIndex = 0; FrameIndex < FrameCount; ++FrameIndex) {
            REQUIRE(Engine.StepFrame());
            if (Capture && (FrameIndex % CaptureEvery) == 0u) {
                render::ImageRgba8 Image{};
                REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
                REQUIRE(Image.Width == 160u);
                ++Captures;
            }
        }
        CHECK(Captures == (Capture ? (FrameCount + CaptureEvery - 1u) / CaptureEvery : 0u));
        OutFingerprint = FingerprintSimulationState(Engine);
        Engine.Shutdown();
        return true;
    };

    std::string Reference;
    if (!Run(false, Reference)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping capture determinism test");
    }
    std::string Captured;
    REQUIRE(Run(true, Captured));

    REQUIRE_FALSE(Reference.empty());
    // Compare as text so a failure names the first differing entity/field instead of a hash.
    const bool Identical = (Reference == Captured);
    if (!Identical) {
        const nlohmann::json RefJson = nlohmann::json::parse(Reference);
        const nlohmann::json CapJson = nlohmann::json::parse(Captured);
        const nlohmann::json Patch = nlohmann::json::diff(RefJson, CapJson);
        const std::string PatchText = Patch.dump();
        INFO("First differences (JSON Patch, reference -> captured): " << PatchText.substr(0, 2000));
        CHECK(Identical);
    }
}

}  // namespace

// One test case per scene so CTest runs the four scenes in parallel.
TEST_CASE(
    "Offscreen capture leaves the simulation bit-identical: third person sample",
    "[runtime][render][determinism][m7]"
) {
    CheckCaptureLeavesSimulationIdentical(
        {.ScenePath = "game://scenes/third_person_sample.scene.json", .WithThirdPersonSample = true}
    );
}

TEST_CASE(
    "Offscreen capture leaves the simulation bit-identical: humanoid showcase",
    "[runtime][render][determinism][m7]"
) {
    CheckCaptureLeavesSimulationIdentical({.ScenePath = PLANA_TEST_SCENE_DIR "/m5_humanoid_showcase.scene.json"});
}

TEST_CASE("Offscreen capture leaves the simulation bit-identical: look-dev day", "[runtime][render][determinism][m7]") {
    CheckCaptureLeavesSimulationIdentical({.ScenePath = "engine://scenes/lookdev_day.scene.json"});
}

// The stage (105 local lights, volumetric fog, animated character) with its timeline driving camera and moon.
TEST_CASE(
    "Offscreen capture leaves the simulation bit-identical: stage timeline",
    "[runtime][render][determinism][m7]"
) {
    CheckCaptureLeavesSimulationIdentical({.ScenePath = PLANA_TEST_SCENE_DIR "/m8_stage_timeline.scene.json"});
}
