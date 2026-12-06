#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"

// One golden per Stage 2 sample game: the opening view of its scene with its game module running, so a change that
// breaks how a sample looks (scene, camera rig, materials, character) shows up in CI. These goldens were captured
// in CI on Lavapipe (a missing golden's frame is in the `test-images` artifact as missing_golden_<name>.png), not
// on the reference PC.

namespace {

using namespace plana;

// Ticks before the capture: the character lands on the floor, the camera rig settles and TAA / AO history fills.
constexpr u64 SettleFrames = 30;

void CheckSampleGolden(std::string_view ScenePath, gameplay::IGameModule& Module, std::string_view Golden) {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-sample-golden", ScenePath, 320, 240);
    Config.EnableGpuValidation = true;
    Config.EnableHotReload = false;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sample game golden");
    }
    REQUIRE(Engine.StepFrames(SettleFrames) == SettleFrames);
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    REQUIRE(Captured.Width == 320u);
    REQUIRE(Captured.Height == 240u);
    const std::filesystem::path GoldenPath = test::GetGoldenDirectory() / Golden;
    if (!test::CaptureGoldenIfMissing(GoldenPath, Captured)) {
        render::ImageRgba8 Expected{};
        REQUIRE(render::LoadPng(GoldenPath.string(), Expected));
        // The golden is a Lavapipe frame: Lavapipe against it is the same renderer, so only thread-order noise is
        // allowed; a hardware GPU gets the relaxed hardware <-> Lavapipe thresholds of the other goldens.
        const bool SameRenderer = TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer;
        render::GoldenDiffThresholds Thresholds{};
        Thresholds.MaxRmse = SameRenderer ? 0.005 : 0.03;
        Thresholds.MinSsim = SameRenderer ? 0.995 : 0.94;
        const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
        INFO(Golden << " RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
        CHECK(Diff.Passed);
    }
    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);
    Engine.Shutdown();
}

}  // namespace

TEST_CASE("First Person Sample golden image", "[games][first_person_sample][render][golden]") {
    games::first_person_sample::FirstPersonSampleModule Module;
    CheckSampleGolden("game://scenes/first_person_sample.scene.json", Module, "first_person_sample_320x240.png");
}

TEST_CASE("Third Person Sample golden image", "[games][third_person_sample][render][golden]") {
    games::third_person_sample::ThirdPersonSampleModule Module;
    CheckSampleGolden("game://scenes/third_person_sample.scene.json", Module, "third_person_sample_320x240.png");
}
