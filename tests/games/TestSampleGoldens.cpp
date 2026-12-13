#include <catch2/catch_test_macros.hpp>
#include <string_view>
#include <print>
#include "plana/core/CanonicalJson.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"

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
// breaks how a sample looks (scene, camera rig, materials, character) shows up in CI.

namespace {

using namespace plana;

// Ticks before the capture: the character lands on the floor and the camera rig settles.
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
    test::TurnOffAntiAliasingForGolden(Engine);
    for (u64 F = 0; F < SettleFrames; ++F) {
        REQUIRE(Engine.StepFrames(1) == 1);
        Engine.GetWorld().Each<anim::AnimatorRuntimeComponent>([&](world::EntityId E, const anim::AnimatorRuntimeComponent&) {
            const core::Json J = Engine.GetAnimationEngine().InspectEntity(Engine.GetWorld(), E);
            std::println(stderr, "PROBE {} {} {}", static_cast<i32>(F), core::ToCompactJsonText(J["motion_matching"]["last_search"]), J.StringOr("active_clip"));
            std::println(stderr, "PROBE2 {} {}", static_cast<i32>(F), core::ToCompactJsonText(core::Json{J["motion_matching"]["clip_index"].AsF64().value_or(-9.0) * 1000.0 + J["motion_matching"]["clip_time_sec"].AsF64().value_or(0.0)}));
        });
    }
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    REQUIRE(Captured.Width == 320u);
    REQUIRE(Captured.Height == 240u);
    test::CheckGoldenImage(Golden, Captured, TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer);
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
