#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestGpu.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/games/vehicle_sandbox/VehicleSandboxModule.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

// M7 Exit criterion: an offscreen capture (`render.capture` -> Runtime::RenderAndCaptureOffscreen) and render
// extraction only read the world. A run that captures every few frames must end in the bit-identical simulation
// state of a run that never captures. Written before the M7 Runtime split so the split is checked against it.
// M8 W0 adds the M7 stage scene, whose lights the M8 timeline will key.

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
    bool WithVehicleSandbox = false;
};

// Drives the player on foot, into the vehicle, and down the road so physics, character, vehicle and the
// game module all run while capturing (the same opening as the M4 1,000-frame replay).
[[nodiscard]] std::vector<platform::InputFrame> BuildInputScript() {
    std::vector<platform::InputFrame> Script(FrameCount);
    for (usize Idx = 0; Idx < Script.size(); ++Idx) {
        platform::InputFrame& Frame = Script[Idx];
        Frame.Tick = Idx;
        Frame.DeltaSeconds = 1.0f / 60.0f;
        if (Idx < 35u) {
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Idx == 10u) {
                Frame.SetButtonDown(platform::InputButton::Jump, true);
            }
        } else if (Idx == 45u) {
            Frame.SetButtonDown(platform::InputButton::Interact, true);
        } else if (Idx >= 65u) {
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
    for (const world::EntityId Ent : SimWorld.GetAliveEntitiesSorted()) {
        nlohmann::json EntJson = SimWorld.SerializeEntity(Ent, core::FieldFlags::Inspectable);
        const std::span<const core::Mat4> Pose = Engine.GetAnimation().FindModelSpaceMatrices(Ent);
        if (!Pose.empty()) {
            std::vector<u32> PoseBits(Pose.size() * 16u);
            std::memcpy(PoseBits.data(), Pose.data(), PoseBits.size() * sizeof(u32));
            EntJson["pose_bits"] = std::move(PoseBits);
        }
        Entities.push_back(std::move(EntJson));
    }
    return Entities.dump();
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig(std::string_view ScenePath, gameplay::IGameModule* Module) {
    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-capture-determinism";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDirectory = GetContentDirectory().string();
    Cfg.InitialScenePath = std::string(ScenePath);
    Cfg.Window.Width = 160;
    Cfg.Window.Height = 120;
    Cfg.FixedTimestepSeconds = 1.0 / 60.0;
    Cfg.RandomSeed = 0x504C414E415F4D37ULL;
    Cfg.DeterministicClock = true;
    Cfg.WorkerThreads = 4;
    Cfg.EnableHotReload = false;
    Cfg.GameModule = Module;
    return Cfg;
}

}  // namespace

TEST_CASE(
    "Offscreen capture and render extraction leave the simulation bit-identical",
    "[runtime][render][determinism][m7]"
) {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    static constexpr std::array<CaptureCase, 4> Cases = {{
        {.ScenePath = "game://scenes/m4_vehicle_sandbox.scene.json", .WithVehicleSandbox = true},
        {.ScenePath = "engine://scenes/m5_humanoid_showcase.scene.json", .WithVehicleSandbox = true},
        {.ScenePath = "engine://scenes/lookdev_day.scene.json"},
        // M8 W0: the stage (105 local lights, volumetric fog, animated character) before timeline keys drive it.
        {.ScenePath = "engine://scenes/m7_stage_showcase.scene.json"},
    }};

    for (const CaptureCase& Case : Cases) {
        DYNAMIC_SECTION("Scene " << Case.ScenePath) {
            const std::vector<platform::InputFrame> Script = BuildInputScript();

            // Runs the scripted frames; with Capture set, also captures after every CaptureEvery-th frame.
            const auto Run = [&](bool Capture, std::string& OutFingerprint) {
                std::unique_ptr<games::vehicle_sandbox::VehicleSandboxModule> Module;
                if (Case.WithVehicleSandbox) {
                    Module = std::make_unique<games::vehicle_sandbox::VehicleSandboxModule>();
                }
                runtime::Runtime Engine;
                if (!Engine.Initialize(MakeConfig(Case.ScenePath, Module.get()))) {
                    return false;
                }
                for (const platform::InputFrame& Frame : Script) {
                    Engine.GetPlatform().InjectInput(Frame);
                }
                u64 Captures = 0;
                for (u64 FrameIdx = 0; FrameIdx < FrameCount; ++FrameIdx) {
                    REQUIRE(Engine.StepFrame());
                    if (Capture && (FrameIdx % CaptureEvery) == 0u) {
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
                core::Logger::SetConsoleEnabled(PrevConsole);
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
    }

    core::Logger::SetConsoleEnabled(PrevConsole);
}
