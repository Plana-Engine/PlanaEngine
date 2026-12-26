#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestSimulationFingerprint.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr u64 FrameCount = 120;
constexpr u64 CaptureEvery = 7;

[[nodiscard]] std::vector<platform::InputFrame> BuildInputScript() {
    std::vector<platform::InputFrame> Script(FrameCount);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;
        if (Index < 35u) {
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Index == 10u) {
                Frame.SetKeyDown(platform::KeyCode::Space, true);
            }
        } else if (Index == 45u) {
            Frame.SetKeyDown(platform::KeyCode::KeyE, true);
        } else if (Index >= 65u) {
            Frame.InjectedRightTrigger = 1.0f;
            Frame.SetKeyDown(platform::KeyCode::KeyW, true);
        }
    }
    return Script;
}

[[nodiscard]] core::Result<void> StartEngine(runtime::Runtime& Engine, gameplay::IGameModule& Module) {
    runtime::RuntimeConfig Config = plana::test::MakeGpuSceneConfig(
        "plana-capture-determinism",
        "game://scenes/third_person_sample.scene.json",
        160,
        120
    );
    Config.RandomSeed = 0x504C414E415F4D37ULL;
    Config.WorkerThreads = 4;
    Config.EnableHotReload = false;
    return Engine.Initialize(Config, &Module);
}

}  // namespace

TEST_CASE("Offscreen capture leaves the simulation bit-identical", "[runtime][render][determinism][slow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::vector<platform::InputFrame> Script = BuildInputScript();

    const auto Run = [&](bool Capture, std::string& OutFingerprint) {
        games::third_person_sample::ThirdPersonSampleModule Module;
        runtime::Runtime Engine;
        if (!StartEngine(Engine, Module)) {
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
        OutFingerprint = test::FingerprintSimulationState(Engine);
        Engine.Shutdown();
        return true;
    };

    std::string Reference;
    if (!Run(false, Reference)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping capture determinism test");
    }
    std::string Captured;
    REQUIRE(Run(true, Captured));

    test::CheckFingerprintsEqual(Reference, Captured, "reference -> captured");
}
