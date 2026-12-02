#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// M7 W7: volumetric fog (froxels + height fog) and ray-marched spot beams on the m7_volumetric_beams scene.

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

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m7-volumetrics";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "engine://scenes/m7_volumetric_beams.scene.json";
    Cfg.Window.Width = 320;
    Cfg.Window.Height = 240;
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

void SetFogProfile(runtime::Runtime& Engine, const std::string& Profile) {
    Engine.GetWorld().EachDeterministic<world::EnvironmentComponent>([&](world::EntityId,
                                                                         world::EnvironmentComponent& Env) {
        Env.FogProfile = Profile;
    });
}

// Beam region: the air column under the overhead spot (x 0 m, y 1.5..3 m) against the night sky.
struct Regions {
    double Beam = 0.0;
    double Outside = 0.0;
};

[[nodiscard]] Regions Measure(const render::ImageRgba8& Image) {
    return Regions{
        .Beam = MeanLuma(Image, 152, 35, 168, 80),
        .Outside = MeanLuma(Image, 40, 35, 80, 80),
    };
}

}  // namespace

TEST_CASE("Environment look profiles validate fog parameters", "[runtime][volumetrics][m7]") {
    runtime::EnvironmentLookParams Params{};
    std::string Error;
    CHECK(runtime::EnvironmentLookParams::Validate(Params, Error));

    render::RenderVolumetricSettings Settings{};
    Params.ApplyTo(Settings);
    CHECK_FALSE(Settings.Enabled);
    Params.FogEnabled = true;
    Params.FogDensity = 0.05f;
    Params.ApplyTo(Settings);
    CHECK(Settings.Enabled);

    runtime::EnvironmentLookParams Bad = Params;
    Bad.FroxelSlices = 4u;
    CHECK_FALSE(runtime::EnvironmentLookParams::Validate(Bad, Error));
    Bad = Params;
    Bad.Anisotropy = 0.99f;
    CHECK_FALSE(runtime::EnvironmentLookParams::Validate(Bad, Error));
    Bad = Params;
    Bad.TemporalBlend = 1.0f;
    CHECK_FALSE(runtime::EnvironmentLookParams::Validate(Bad, Error));
}

TEST_CASE("M7 volumetrics: haze shows spot beams and leaves the dark sky dark", "[render][volumetrics][m7]") {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 volumetrics test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    REQUIRE(Engine.GetEnvironmentLook().HasProfile("stage_haze_beams"));
    REQUIRE(Engine.GetEnvironmentLook().HasProfile("stage_haze"));
    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);

    // Hybrid: froxel haze + ray-marched beam (the scene's profile).
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(Ren->GetLastFrameStats().VolumetricBeams == 1u);
    CHECK(Ren->GetLastFrameStats().VolumetricFroxels > 0u);
    const nlohmann::json VolJson = Ren->Inspect()["volumetrics"];
    CHECK(VolJson["enabled"].get<bool>());
    CHECK(VolJson["temporal_history"].get<bool>());
    render::ImageRgba8 Hybrid{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Hybrid, true));

    // Froxels only.
    SetFogProfile(Engine, "stage_haze");
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(Ren->GetLastFrameStats().VolumetricBeams == 0u);
    CHECK(Ren->GetLastFrameStats().VolumetricFroxels > 0u);
    render::ImageRgba8 FroxelOnly{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(FroxelOnly, true));

    // No fog.
    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(Ren->GetLastFrameStats().VolumetricFroxels == 0u);
    CHECK_FALSE(Ren->Inspect()["volumetrics"]["enabled"].get<bool>());
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));

    const Regions HybridLuma = Measure(Hybrid);
    const Regions FroxelLuma = Measure(FroxelOnly);
    const Regions ClearLuma = Measure(Clear);
    INFO("beam luma hybrid=" << HybridLuma.Beam << " froxel=" << FroxelLuma.Beam << " clear=" << ClearLuma.Beam);
    INFO(
        "outside luma hybrid=" << HybridLuma.Outside << " froxel=" << FroxelLuma.Outside
                               << " clear=" << ClearLuma.Outside
    );
    CHECK(HybridLuma.Beam > ClearLuma.Beam + 0.05);
    CHECK(FroxelLuma.Beam > ClearLuma.Beam + 0.03);
    // Away from the beam the haze only carries the faint ambient / moonlight term.
    CHECK(HybridLuma.Outside < HybridLuma.Beam * 0.6);
    CHECK(FroxelLuma.Outside < FroxelLuma.Beam * 0.6);

    const rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    CHECK(Val.ErrorCount == 0u);
    CHECK(Val.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("M7 volumetric beam golden image", "[render][volumetrics][golden][m7]") {
    const std::filesystem::path GoldenPath = GetGoldenDir() / "m7_volumetric_beams_320x240.png";
    if (!std::filesystem::exists(GoldenPath)) {
        SKIP("Golden not captured yet (captured on the reference PC): " << GoldenPath.string());
    }
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 volumetric golden");
    }
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    render::ImageRgba8 Expected{};
    REQUIRE(render::LoadPng(GoldenPath.string(), Expected));
    render::GoldenDiffThresholds Thresholds{};
    Thresholds.MaxRmse = 0.03;
    Thresholds.MinSsim = 0.96;
    const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
    INFO("Golden RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
    CHECK(Diff.Passed);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}
