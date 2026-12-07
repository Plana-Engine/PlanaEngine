#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/EngineTuningStore.h"
#include "plana/world/World.h"

// The night stage (stage_timeline, scripts/generate_stage_timeline_scene.py) with 100+ local lights, spot
// shadow atlas, froxel-only volumetric haze (spot beam ray marching is reserved for close-up shots, see
// volumetric_beams), the Toon heroine and Bloom + DoF.

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig(u32 Width, u32 Height) {
    return plana::test::MakeGpuSceneConfig(
        "plana-stage-lighting",
        PLANA_TEST_SCENE_DIR "/stage_timeline.scene.json",
        Width,
        Height
    );
}

}  // namespace

TEST_CASE("Stage showcase lights 100+ local lights with shadows and froxel haze", "[render][stage]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig(320, 240))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping stage showcase test");
    }
    Engine.GetEngineTuning().EditEngineParams([](world::EngineTuningParams& Params) {
        Params.AutoExposureEnabled = false;
    });
    // Render extraction only runs with graphics, so the headless access-check test cannot cover it.
    Engine.GetSystems().SetAccessCheckEnabled(true);
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    std::string UndeclaredAccess;
    for (const auto& Violation : Engine.GetSystems().GetAccessViolations()) {
        UndeclaredAccess += Violation.System + ":";
        for (const std::string& Component : Violation.Components) {
            UndeclaredAccess += " " + Component;
        }
        UndeclaredAccess += "\n";
    }
    INFO("Add these components to the system's Reads or Writes:\n" << UndeclaredAccess);
    CHECK(UndeclaredAccess.empty());

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const render::RenderFrameStats& Stats = TargetRenderer->GetLastFrameStats();
    CHECK(Stats.LocalLights >= 100u);
    CHECK(Stats.LocalShadowTiles >= 1u);
    CHECK(Stats.VolumetricFroxels > 0u);
    // Stage_show draws its brightest spots as analytic beams (up to BeamMaxLights 8).
    CHECK(Stats.VolumetricBeams >= 1u);
    CHECK(Stats.VolumetricBeams <= 8u);
    CHECK(Stats.ToonInstances >= 1u);
    const nlohmann::json Inspect = TargetRenderer->Inspect();
    CHECK(Inspect["local_lights"]["light_count"].get<u32>() >= 100u);
    CHECK(Inspect["local_lights"]["toon_key_light_index"].get<i64>() >= 0);
    CHECK(Inspect["volumetrics"]["enabled"].get<bool>());
    CHECK(Inspect["volumetrics"]["beam_method"].get<std::string>() == "analytic");
    render::ImageRgba8 Hazy{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Hazy, true));

    Engine.GetWorld().EachDeterministic<world::EnvironmentComponent>([](world::EntityId,
                                                                        world::EnvironmentComponent& Environment) {
        Environment.FogProfile.clear();
    });
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels == 0u);
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));

    // The air above the stage deck is lit by the spot lights scattering in the haze.
    const double HazyAir = plana::test::MeanLuma(Hazy, 0, 8, 320, 60);
    const double ClearAir = plana::test::MeanLuma(Clear, 0, 8, 320, 60);
    INFO("air luma hazy=" << HazyAir << " clear=" << ClearAir);
    CHECK(HazyAir > ClearAir + 0.02);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("1080p stage showcase holds the 60 FPS GPU budget", "[render][stage][perf]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = MakeConfig(1920, 1080);
    Config.EnableGpuValidation = false;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping stage perf test");
    }
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const rhi::DeviceProperties& Props = TargetRenderer->GetDevice().GetProperties();
    if (Props.IsSoftwareRasterizer) {
        Engine.Shutdown();
        SKIP("1080p stage budget is measured on hardware GPUs only (scripts/benchmark.ps1 -Benchmark Stage)");
    }
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    f64 TotalGpuMs = 0.0;
    for (i32 Frame = 0; Frame < 16; ++Frame) {
        REQUIRE(Engine.StepFrame());
        TotalGpuMs += TargetRenderer->GetLastFrameStats().GpuFrameTimeMs;
    }
    const f64 AverageGpuMs = TotalGpuMs / 16.0;
    INFO("1080p stage AverageGpuMs=" << AverageGpuMs);
    CHECK(TargetRenderer->GetLastFrameStats().LocalLights >= 100u);
#if defined(NDEBUG)
    // Budget: 1080p 60 FPS (< 16.67 ms GPU frame time) on hardware GPUs.
    CHECK(AverageGpuMs < 16.67);
#endif

    Engine.Shutdown();
}
