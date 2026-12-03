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

// M7 Exit Gate: the stage lighting showcase (scripts/build_m7_stage_scene.py) with 100+ local lights, spot shadow
// atlas, froxel-only volumetric haze (spot beam ray marching is reserved for close-up shots, see
// m7_volumetric_beams), the Toon heroine and Bloom + DoF.

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] std::filesystem::path GetGoldenDir() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig(u32 Width, u32 Height) {
    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m7-stage";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "engine://scenes/m7_stage_showcase.scene.json";
    Cfg.Window.Width = Width;
    Cfg.Window.Height = Height;
    return Cfg;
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
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig(320, 240))) {
        core::Logger::SetConsoleEnabled(PrevConsole);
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

    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);
    const render::RenderFrameStats& Stats = Ren->GetLastFrameStats();
    CHECK(Stats.LocalLights >= 100u);
    CHECK(Stats.LocalShadowTiles >= 1u);
    CHECK(Stats.VolumetricFroxels > 0u);
    // M8 R1: stage_show draws its brightest spots as analytic beams (up to BeamMaxLights 8).
    CHECK(Stats.VolumetricBeams >= 1u);
    CHECK(Stats.VolumetricBeams <= 8u);
    CHECK(Stats.ToonInstances >= 1u);
    const nlohmann::json Inspect = Ren->Inspect();
    CHECK(Inspect["local_lights"]["light_count"].get<u32>() >= 100u);
    CHECK(Inspect["local_lights"]["toon_key_light_index"].get<i64>() >= 0);
    CHECK(Inspect["volumetrics"]["enabled"].get<bool>());
    CHECK(Inspect["volumetrics"]["beam_method"].get<std::string>() == "analytic");
    render::ImageRgba8 Hazy{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Hazy, true));

    Engine.GetWorld().EachDeterministic<world::EnvironmentComponent>([](world::EntityId,
                                                                        world::EnvironmentComponent& Env) {
        Env.FogProfile.clear();
    });
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(Ren->GetLastFrameStats().VolumetricFroxels == 0u);
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));

    // The air above the stage deck is lit by the spot lights scattering in the haze.
    const double HazyAir = MeanLuma(Hazy, 0, 8, 320, 60);
    const double ClearAir = MeanLuma(Clear, 0, 8, 320, 60);
    INFO("air luma hazy=" << HazyAir << " clear=" << ClearAir);
    CHECK(HazyAir > ClearAir + 0.02);

    const rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    CHECK(Val.ErrorCount == 0u);
    CHECK(Val.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("M7 stage showcase golden image", "[render][stage][golden][m7]") {
    const std::filesystem::path GoldenPath = GetGoldenDir() / "m7_stage_showcase_320x240.png";
    if (!std::filesystem::exists(GoldenPath)) {
        SKIP("Golden not captured yet (captured on the reference PC): " << GoldenPath.string());
    }
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig(320, 240))) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 stage golden");
    }
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    render::ImageRgba8 Expected{};
    REQUIRE(render::LoadPng(GoldenPath.string(), Expected));
    render::GoldenDiffThresholds Thresholds{};
    Thresholds.MaxRmse = 0.03;
    Thresholds.MinSsim = Engine.GetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer ? 0.94 : 0.96;
    const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
    INFO("Golden RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
    CHECK(Diff.Passed);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("M7 Exit Gate: 1080p stage showcase holds the 60 FPS GPU budget", "[render][stage][perf][m7]") {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Cfg = MakeConfig(1920, 1080);
    Cfg.EnableGpuValidation = false;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Cfg)) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 stage perf test");
    }
    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);
    const rhi::DeviceProperties& Props = Ren->GetDevice().GetProperties();
    if (Props.IsSoftwareRasterizer) {
        Engine.Shutdown();
        core::Logger::SetConsoleEnabled(PrevConsole);
        SKIP("1080p stage budget is measured on hardware GPUs only (scripts/benchmark_m7.ps1)");
    }
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    f64 TotalGpuMs = 0.0;
    for (int Frame = 0; Frame < 16; ++Frame) {
        REQUIRE(Engine.StepFrame());
        TotalGpuMs += Ren->GetLastFrameStats().GpuFrameTimeMs;
    }
    const f64 AvgGpuMs = TotalGpuMs / 16.0;
    INFO("M7 1080p stage AvgGpuMs=" << AvgGpuMs);
    CHECK(Ren->GetLastFrameStats().LocalLights >= 100u);
#if defined(NDEBUG)
    // M7 Exit Criterion: 1080p 60 FPS (< 16.67 ms GPU frame time) on hardware GPUs.
    CHECK(AvgGpuMs < 16.67);
#endif

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}
