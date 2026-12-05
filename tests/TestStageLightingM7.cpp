#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// M7 Exit Gate: the night stage (m8_stage_timeline, scripts/build_m8_stage_scene.py) with 100+ local lights, spot
// shadow atlas, froxel-only volumetric haze (spot beam ray marching is reserved for close-up shots, see
// m7_volumetric_beams), the Toon heroine and Bloom + DoF.

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig(u32 Width, u32 Height) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m7-stage";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/m8_stage_timeline.scene.json";
    Config.Window.Width = Width;
    Config.Window.Height = Height;
    return Config;
}

[[nodiscard]] double MeanLuma(const render::ImageRgba8& Image, u32 X0, u32 Y0, u32 X1, u32 Y1) {
    double Sum = 0.0;
    u64 Count = 0;
    for (u32 Y = Y0; Y < Y1; ++Y) {
        for (u32 X = X0; X < X1; ++X) {
            const usize Index = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
            Sum += (0.2126 * Image.Pixels[Index]) + (0.7152 * Image.Pixels[Index + 1u]) +
                (0.0722 * Image.Pixels[Index + 2u]);
            ++Count;
        }
    }
    return (Count > 0u) ? (Sum / (255.0 * static_cast<double>(Count))) : 0.0;
}

}  // namespace

TEST_CASE("M7 stage showcase lights 100+ local lights with shadows and froxel haze", "[render][stage][m7]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig(320, 240))) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 stage showcase test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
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
    // M8 R1: stage_show draws its brightest spots as analytic beams (up to BeamMaxLights 8).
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
    const double HazyAir = MeanLuma(Hazy, 0, 8, 320, 60);
    const double ClearAir = MeanLuma(Clear, 0, 8, 320, 60);
    INFO("air luma hazy=" << HazyAir << " clear=" << ClearAir);
    CHECK(HazyAir > ClearAir + 0.02);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M7 Exit Gate: 1080p stage showcase holds the 60 FPS GPU budget", "[render][stage][perf][m7]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config = MakeConfig(1920, 1080);
    Config.EnableGpuValidation = false;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 stage perf test");
    }
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const rhi::DeviceProperties& Props = TargetRenderer->GetDevice().GetProperties();
    if (Props.IsSoftwareRasterizer) {
        Engine.Shutdown();
        core::Logger::SetConsoleEnabled(PreviousConsole);
        SKIP("1080p stage budget is measured on hardware GPUs only (scripts/benchmark_m8.ps1)");
    }
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    f64 TotalGpuMs = 0.0;
    for (int Frame = 0; Frame < 16; ++Frame) {
        REQUIRE(Engine.StepFrame());
        TotalGpuMs += TargetRenderer->GetLastFrameStats().GpuFrameTimeMs;
    }
    const f64 AverageGpuMs = TotalGpuMs / 16.0;
    INFO("M7 1080p stage AverageGpuMs=" << AverageGpuMs);
    CHECK(TargetRenderer->GetLastFrameStats().LocalLights >= 100u);
#if defined(NDEBUG)
    // M7 Exit Criterion: 1080p 60 FPS (< 16.67 ms GPU frame time) on hardware GPUs.
    CHECK(AverageGpuMs < 16.67);
#endif

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
