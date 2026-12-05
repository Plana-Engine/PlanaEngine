#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] std::filesystem::path GetGoldenDirectory() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m7-volumetrics";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/m7_volumetric_beams.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;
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

void SetFogProfile(runtime::Runtime& Engine, const std::string& Profile) {
    Engine.GetWorld().EachDeterministic<world::EnvironmentComponent>([&](world::EntityId,
                                                                         world::EnvironmentComponent& Environment) {
        Environment.FogProfile = Profile;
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

// M8 R1: mean absolute 4-neighbor Laplacian of luma (0..1) over a pixel rectangle: the per-pixel speckle a dithered
// beam leaves after TAA. Smooth gradients and soft shadow edges contribute little.
[[nodiscard]] double HighFrequencyNoise(const render::ImageRgba8& Image, u32 X0, u32 Y0, u32 X1, u32 Y1) {
    const auto Luma = [&](u32 X, u32 Y) {
        const usize Index = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
        return ((0.2126 * Image.Pixels[Index]) + (0.7152 * Image.Pixels[Index + 1u]) +
                (0.0722 * Image.Pixels[Index + 2u])) /
            255.0;
    };
    double Sum = 0.0;
    u64 Count = 0;
    for (u32 Y = std::max(Y0, 1u); Y + 1u < std::min(Y1, Image.Height); ++Y) {
        for (u32 X = std::max(X0, 1u); X + 1u < std::min(X1, Image.Width); ++X) {
            Sum += std::abs((4.0 * Luma(X, Y)) - Luma(X - 1u, Y) - Luma(X + 1u, Y) - Luma(X, Y - 1u) - Luma(X, Y + 1u));
            ++Count;
        }
    }
    return (Count > 0u) ? (Sum / static_cast<double>(Count)) : 0.0;
}

// M8 W0: light step harness. Holds the camera still, lets the fog history settle, multiplies every spot light's
// intensity by IntensityScale between two rendered frames, and records the beam-region luma of each rendered frame
// after the step. R2 (fog history clamp) asserts FramesTo95Percent <= 2.
struct LightStepResponse {
    double Before = 0.0;
    double After = 0.0;
    std::vector<double> Series;
    // First frame after the step whose luma covers 95% of the Before -> After change (Series.size() if never).
    usize FramesTo95Percent = 0;
};

[[nodiscard]] LightStepResponse MeasureLightStep(
    runtime::Runtime& Engine,
    f32 IntensityScale,
    u32 SettleFrames,
    u32 ResponseFrames
) {
    // Each offscreen capture renders one frame without stepping the simulation, so the fog history advances one
    // frame per capture while every other input stays fixed.
    render::ImageRgba8 Image{};
    for (u32 Frame = 0; Frame < SettleFrames; ++Frame) {
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
    }
    LightStepResponse Response{};
    Response.Before = Measure(Image).Beam;
    Engine.GetWorld().EachDeterministic<world::SpotLightComponent>([&](world::EntityId,
                                                                       world::SpotLightComponent& Spot) {
        Spot.IntensityLm *= IntensityScale;
    });
    for (u32 Frame = 0; Frame < ResponseFrames; ++Frame) {
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        Response.Series.push_back(Measure(Image).Beam);
    }
    Response.After = Response.Series.back();
    const double Target = 0.95 * std::abs(Response.After - Response.Before);
    const auto Reached = std::ranges::find_if(Response.Series, [&](double Luma) {
        return std::abs(Luma - Response.Before) >= Target;
    });
    Response.FramesTo95Percent = static_cast<usize>(Reached - Response.Series.begin()) + 1u;
    return Response;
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
    CHECK(Settings.BeamMethod == render::SpotBeamMethod::Analytic);
    CHECK(Settings.BeamMaxLights == 8u);
    Params.BeamMethod = render::SpotBeamMethod::Raymarch;
    Params.ApplyTo(Settings);
    CHECK(Settings.BeamMethod == render::SpotBeamMethod::Raymarch);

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
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 volumetrics test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    REQUIRE(Engine.GetEnvironmentLook().HasProfile("stage_haze_beams"));
    REQUIRE(Engine.GetEnvironmentLook().HasProfile("stage_haze"));
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // Hybrid: froxel haze + ray-marched beam (the scene's profile).
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 1u);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels > 0u);
    const nlohmann::json VolumeJson = TargetRenderer->Inspect()["volumetrics"];
    CHECK(VolumeJson["enabled"].get<bool>());
    CHECK(VolumeJson["temporal_history"].get<bool>());
    render::ImageRgba8 Hybrid{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Hybrid, true));

    // Froxels only.
    SetFogProfile(Engine, "stage_haze");
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 0u);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels > 0u);
    render::ImageRgba8 FroxelOnly{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(FroxelOnly, true));

    // No fog.
    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels == 0u);
    CHECK_FALSE(TargetRenderer->Inspect()["volumetrics"]["enabled"].get<bool>());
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

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Street night haze shows spot beams with a thinner veil than stage_show", "[render][volumetrics]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping street night haze test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    REQUIRE(Engine.GetEnvironmentLook().HasProfile("street_night_beams"));
    REQUIRE(Engine.GetEnvironmentLook().HasProfile("stage_show"));

    const auto Capture = [&](const std::string& Profile) {
        SetFogProfile(Engine, Profile);
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Measure(Image);
    };
    const Regions Street = Capture("street_night_beams");
    const Regions Show = Capture("stage_show");
    const Regions Clear = Capture("");
    INFO("beam luma street=" << Street.Beam << " show=" << Show.Beam << " clear=" << Clear.Beam);
    INFO("outside luma street=" << Street.Outside << " show=" << Show.Outside << " clear=" << Clear.Outside);
    // The shaft still reads, while the air away from it stays darker than under the denser stage haze (an open
    // street has no backdrop to hide that veil).
    CHECK(Street.Beam > Clear.Beam + 0.03);
    CHECK(Street.Outside < Street.Beam * 0.6);
    CHECK(Street.Outside <= Show.Outside);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M7 volumetric beam golden image", "[render][volumetrics][golden][m7]") {
    const std::filesystem::path GoldenPath = GetGoldenDirectory() / "m7_volumetric_beams_320x240.png";
    if (!std::filesystem::exists(GoldenPath)) {
        SKIP("Golden not captured yet (captured on the reference PC): " << GoldenPath.string());
    }
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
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
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

// Mean over the image of |L(x - 1) - 2 L(x) + L(x + 1)| (horizontal luma curvature) on columns x = Phase mod Tile,
// divided by the same mean over all other columns. Trilinear froxel reads put a slope kink at every cell center
// (x = Tile / 2 mod Tile), so a visible tile grid shows up as a ratio above 1.
[[nodiscard]] double TileGridRatio(const render::ImageRgba8& Image, u32 Tile) {
    const auto Luma = [&Image](u32 X, u32 Y) {
        const usize Index = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
        return (0.2126 * Image.Pixels[Index]) + (0.7152 * Image.Pixels[Index + 1u]) +
            (0.0722 * Image.Pixels[Index + 2u]);
    };
    double OnGrid = 0.0;
    double OffGridSum = 0.0;
    u64 OnCount = 0;
    u64 OffGridCount = 0;
    for (u32 Y = 0; Y < Image.Height; ++Y) {
        for (u32 X = 1; X + 1u < Image.Width; ++X) {
            const double Curvature = std::abs(Luma(X - 1u, Y) - (2.0 * Luma(X, Y)) + Luma(X + 1u, Y));
            if ((X % Tile) == (Tile / 2u)) {
                OnGrid += Curvature;
                ++OnCount;
            } else {
                OffGridSum += Curvature;
                ++OffGridCount;
            }
        }
    }
    if (OnCount == 0u || OffGridCount == 0u || OffGridSum <= 0.0) {
        return 1.0;
    }
    return (OnGrid / static_cast<double>(OnCount)) / (OffGridSum / static_cast<double>(OffGridCount));
}

// Mean absolute per-channel difference of two same-sized captures in [0, 1].
[[nodiscard]] double MeanFrameDiff(const render::ImageRgba8& A, const render::ImageRgba8& B) {
    if (A.Pixels.size() != B.Pixels.size() || A.Pixels.empty()) {
        return 1.0;
    }
    u64 Sum = 0;
    u64 Count = 0;
    for (usize Index = 0; Index < A.Pixels.size(); ++Index) {
        if ((Index % 4u) != 3u) {
            Sum += static_cast<u64>(std::abs(static_cast<i32>(A.Pixels[Index]) - static_cast<i32>(B.Pixels[Index])));
            ++Count;
        }
    }
    return static_cast<double>(Sum) / (255.0 * static_cast<double>(Count));
}

}  // namespace

TEST_CASE("M8 volumetrics: fog follows a light step within two frames", "[render][volumetrics][m8]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    struct StepCase {
        const char* Profile = "";
        f32 Scale = 1.0f;
    };
    // Froxels only isolate the temporal history; the hybrid profile adds the per-frame beam ray march on top.
    // Raising and lowering the light both show up, since history lag hurts a blackout as much as a flash.
    // stage_haze_m7 is the same haze on the M7 path (unclamped history), recorded for comparison only.
    static constexpr std::array<StepCase, 4> Cases = {{
        {.Profile = "stage_haze", .Scale = 3.0f},
        {.Profile = "stage_haze", .Scale = 1.0f / 3.0f},
        {.Profile = "stage_haze_beams", .Scale = 3.0f},
        {.Profile = "stage_haze_m7", .Scale = 3.0f},
    }};
    for (const StepCase& Case : Cases) {
        DYNAMIC_SECTION("Profile " << Case.Profile << " x" << Case.Scale) {
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeConfig())) {
                core::Logger::SetConsoleEnabled(PreviousConsole);
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M8 light step harness");
            }
            Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
            SetFogProfile(Engine, Case.Profile);
            REQUIRE(Engine.StepFrames(2) == 2ULL);

            const LightStepResponse Response = MeasureLightStep(Engine, Case.Scale, 40u, 60u);
            std::string SeriesText;
            for (const double Luma : Response.Series) {
                SeriesText += std::to_string(Luma).substr(0, 6) + " ";
            }
            WARN(
                "Light step " << Case.Profile << " x" << Case.Scale << ": beam luma " << Response.Before << " -> "
                              << Response.After << ", 95% after " << Response.FramesTo95Percent
                              << " frames. Series: " << SeriesText
            );
            // The step is visible and the history settles within the recorded window.
            CHECK(std::abs(Response.After - Response.Before) > 0.01);
            CHECK(Response.FramesTo95Percent < Response.Series.size());
            if (std::string_view{Case.Profile} != "stage_haze_m7") {
                CHECK(Engine.GetRenderer()->Inspect()["volumetrics"]["stable_froxels"].get<bool>());
                // M8 R2: the clamped history reaches 95% of the new lighting within two frames.
                CHECK(Response.FramesTo95Percent <= 2u);
            }

            Engine.Shutdown();
        }
    }
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M8 volumetrics: stable froxels are no noisier and show less tile grid", "[render][volumetrics][m8]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    struct Measured {
        double FrameDiff = 0.0;
        double GridRatio = 0.0;
    };
    const auto MeasureProfile = [&](const char* Profile, Measured& Out) {
        runtime::Runtime Engine;
        if (!Engine.Initialize(MakeConfig())) {
            return false;
        }
        Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
        SetFogProfile(Engine, Profile);
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        // Three full 16-frame jitter cycles, then a still camera: consecutive captures differ only by fog noise.
        render::ImageRgba8 Previous{};
        for (u32 Frame = 0; Frame < 48u; ++Frame) {
            REQUIRE(Engine.RenderAndCaptureOffscreen(Previous, true));
        }
        constexpr u32 Samples = 16u;
        double DiffSum = 0.0;
        double GridSum = 0.0;
        for (u32 Frame = 0; Frame < Samples; ++Frame) {
            render::ImageRgba8 Next{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Next, true));
            DiffSum += MeanFrameDiff(Previous, Next);
            GridSum += TileGridRatio(Next, 8u);
            Previous = std::move(Next);
        }
        Out.FrameDiff = DiffSum / static_cast<double>(Samples);
        Out.GridRatio = GridSum / static_cast<double>(Samples);
        const rhi::ValidationStats Value = Engine.GetRenderer()->GetDevice().GetValidationStats();
        CHECK(Value.ErrorCount == 0u);
        Engine.Shutdown();
        return true;
    };

    Measured Legacy{};
    Measured Stable{};
    if (!MeasureProfile("stage_haze_m7", Legacy)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M8 stable froxel comparison");
    }
    REQUIRE(MeasureProfile("stage_haze", Stable));
    WARN(
        "Froxel noise / grid: M7 path diff " << Legacy.FrameDiff << " grid " << Legacy.GridRatio << " | stable diff "
                                             << Stable.FrameDiff << " grid " << Stable.GridRatio
    );
    // Still camera: frame-to-frame change no larger than the M7 path (small slack for 8-bit rounding).
    CHECK(Stable.FrameDiff <= (Legacy.FrameDiff * 1.05) + 2.0e-4);
    // Less curvature concentrated on the froxel cell centers.
    CHECK(Stable.GridRatio < Legacy.GridRatio);
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

// Moves the primary camera; with Cut set, marks the move as a hard cut (CameraComponent::MarkCut).
void PlaceCamera(runtime::Runtime& Engine, const core::WorldPosition64& Position, bool Cut) {
    Engine.GetWorld().EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId, world::TransformComponent& Transform, world::CameraComponent& Camera) {
            Transform.Position = Position;
            if (Cut) {
                Camera.MarkCut();
            }
        }
    );
}

[[nodiscard]] double MeanAbsoluteDiff(const render::ImageRgba8& A, const render::ImageRgba8& B, u32& OutMaxDiff) {
    OutMaxDiff = 0u;
    if (A.Pixels.size() != B.Pixels.size() || A.Pixels.empty()) {
        OutMaxDiff = 255u;
        return 1.0;
    }
    u64 Sum = 0;
    u64 Channels = 0;
    for (usize Index = 0; Index < A.Pixels.size(); ++Index) {
        if ((Index % 4u) == 3u) {
            continue;
        }
        const u32 Diff =
            static_cast<u32>(std::abs(static_cast<i32>(A.Pixels[Index]) - static_cast<i32>(B.Pixels[Index])));
        Sum += Diff;
        ++Channels;
        OutMaxDiff = std::max(OutMaxDiff, Diff);
    }
    return static_cast<double>(Sum) / (255.0 * static_cast<double>(Channels));
}

}  // namespace

TEST_CASE(
    "M8 camera cut: the frame after a cut does not depend on the view before it",
    "[render][volumetrics][camera][m8]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const core::WorldPosition64 StartView{0.0, 2.6, 7.2};
    const core::WorldPosition64 CutView{2.4, 1.7, 5.2};

    // Renders HistoryFrames frames from HistoryView (TAA, froxel fog history and auto exposure all accumulate),
    // moves to CutView (a hard cut when Cut is set) and captures the next frame.
    const auto RenderAfter =
        [&](const core::WorldPosition64& HistoryView, bool Cut, render::ImageRgba8& OutImage, u64& OutCuts) {
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeConfig())) {
                return false;
            }
            world::EngineTuningParams& Params = Engine.GetTuning().GetEngineParamsMutable();
            Params.AntiAliasing = world::TuningAntiAliasingMode::Taa;
            Params.AutoExposureEnabled = true;
            SetFogProfile(Engine, "stage_haze");
            PlaceCamera(Engine, HistoryView, false);
            REQUIRE(Engine.StepFrames(2) == 2ULL);
            render::ImageRgba8 Image{};
            for (u32 Frame = 0; Frame < 20u; ++Frame) {
                REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
            }
            PlaceCamera(Engine, CutView, Cut);
            REQUIRE(Engine.RenderAndCaptureOffscreen(OutImage, true));
            const render::Renderer* TargetRenderer = Engine.GetRenderer();
            REQUIRE(TargetRenderer != nullptr);
            OutCuts = TargetRenderer->Inspect().value("camera_cuts", u64{0});
            Engine.Shutdown();
            return true;
        };

    render::ImageRgba8 CutFromElsewhere{};
    u64 Cuts = 0;
    if (!RenderAfter(StartView, true, CutFromElsewhere, Cuts)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M8 camera cut test");
    }
    CHECK(Cuts == 1u);

    // Reference: the same cut taken while already standing at CutView, so no other view is in any history.
    render::ImageRgba8 CutInPlace{};
    REQUIRE(RenderAfter(CutView, true, CutInPlace, Cuts));
    // Control: the same move without a cut blends the old view in through TAA / fog history / exposure.
    render::ImageRgba8 MovedWithoutCut{};
    REQUIRE(RenderAfter(StartView, false, MovedWithoutCut, Cuts));
    CHECK(Cuts == 0u);

    u32 CutMaxDiff = 0u;
    u32 LagMaxDiff = 0u;
    const double CutDiff = MeanAbsoluteDiff(CutFromElsewhere, CutInPlace, CutMaxDiff);
    const double LagDiff = MeanAbsoluteDiff(MovedWithoutCut, CutInPlace, LagMaxDiff);
    INFO("cut: mean " << CutDiff << " max " << CutMaxDiff << "; no cut: mean " << LagDiff << " max " << LagMaxDiff);
    CHECK(CutMaxDiff <= 2u);
    CHECK(LagDiff > 0.002);
    CHECK(LagDiff > CutDiff * 4.0);

    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M8 analytic beams cut a shadow shaft for shadow-casting spots", "[render][volumetrics][m8]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M8 analytic beam shadow test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // A plate across the cone 0.9 m under the spot: its shadow shaft covers the beam region below it.
    world::World& World = Engine.GetWorld();
    const world::EntityId Plate = World.CreateEntity("BeamOccluder");
    auto& PlateTransform = World.AddOrReplace<world::TransformComponent>(Plate);
    PlateTransform.Position = core::WorldPosition64{0.0, 3.6, 0.0};
    PlateTransform.Scale = core::Vec3{0.8f, 0.05f, 0.8f};
    auto& PlateMesh = World.AddOrReplace<world::StaticMeshComponent>(Plate);
    PlateMesh.MeshAssetPath = "engine://primitives/box";
    PlateMesh.MaterialOverridePath = "engine://materials/checker";

    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));
    const double ClearBeam = Measure(Clear).Beam;

    REQUIRE(Engine.GetEnvironmentLook().HasProfile("stage_haze_beams_analytic"));
    SetFogProfile(Engine, "stage_haze_beams_analytic");
    const auto CaptureBeam = [&](bool CastShadows) {
        World.EachDeterministic<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Spot) {
            Spot.CastShadows = CastShadows;
        });
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 1u);
        CHECK((TargetRenderer->GetLastFrameStats().LocalShadowTiles > 0u) == CastShadows);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Measure(Image).Beam;
    };
    const double Unshadowed = CaptureBeam(false);
    const double Shadowed = CaptureBeam(true);
    INFO("beam luma clear " << ClearBeam << " unshadowed " << Unshadowed << " shadowed " << Shadowed);
    // Without the shadow tap the beam passes through the plate; with it most of the in-scatter below is gone.
    CHECK(Unshadowed > ClearBeam + 0.05);
    CHECK((Shadowed - ClearBeam) < 0.5 * (Unshadowed - ClearBeam));

    // Noise guard (the analytic shadow taps are dithered; the PC comparison caught IGN / R2 stripes the eye sees but
    // a mean does not): around the shaft, the settled analytic beam is no speckier than the ray march reference.
    const auto CaptureNoise = [&](const char* Profile) {
        SetFogProfile(Engine, Profile);
        REQUIRE(Engine.StepFrames(32) == 32ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return HighFrequencyNoise(Image, 120, 20, 200, 110);
    };
    const double AnalyticNoise = CaptureNoise("stage_haze_beams_analytic");
    const double RaymarchNoise = CaptureNoise("stage_haze_beams");
    WARN("shadowed beam noise: analytic " << AnalyticNoise << " raymarch " << RaymarchNoise);
    CHECK(AnalyticNoise <= (RaymarchNoise * 1.25) + 1.0e-3);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Analytic beam shadow shafts are smooth without TAA history", "[render][volumetrics]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping beam shadow smoothness test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // A small block in the cone: its shadow shaft has edges across most of the beam region.
    world::World& World = Engine.GetWorld();
    const world::EntityId Block = World.CreateEntity("BeamOccluder");
    auto& BlockTransform = World.AddOrReplace<world::TransformComponent>(Block);
    BlockTransform.Position = core::WorldPosition64{0.0, 3.6, 0.0};
    BlockTransform.Scale = core::Vec3{0.25f, 0.05f, 0.25f};
    auto& BlockMesh = World.AddOrReplace<world::StaticMeshComponent>(Block);
    BlockMesh.MeshAssetPath = "engine://primitives/box";
    BlockMesh.MaterialOverridePath = "engine://materials/checker";
    World.EachDeterministic<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Spot) {
        Spot.CastShadows = true;
    });

    // A moving performer gives TAA no history to average the shadow dither over, so measure the frames right after
    // the haze appears.
    REQUIRE(Engine.GetEnvironmentLook().HasProfile("stage_haze_beams_analytic"));
    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    SetFogProfile(Engine, "stage_haze_beams_analytic");
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    render::ImageRgba8 FirstFrame{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(FirstFrame, true));
    const double Noise = HighFrequencyNoise(FirstFrame, 120, 20, 200, 110);
    WARN("shadowed beam noise without TAA history: " << Noise);
    // One dithered tap per segment measured 0.013 here; four stratified taps 0.008.
    CHECK(Noise < 0.0105);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M8 analytic beams match the ray march reference", "[render][volumetrics][m8]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M8 beam method test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));
    const double ClearBeam = Measure(Clear).Beam;

    struct MethodCase {
        const char* Profile = "";
        const char* Method = "";
    };
    static constexpr std::array<MethodCase, 2> Cases = {{
        {.Profile = "stage_haze_beams", .Method = "raymarch"},
        {.Profile = "stage_haze_beams_analytic", .Method = "analytic"},
    }};
    double RaymarchGain = 0.0;
    for (const MethodCase& Case : Cases) {
        REQUIRE(Engine.GetEnvironmentLook().HasProfile(Case.Profile));
        SetFogProfile(Engine, Case.Profile);
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        const nlohmann::json VolumeJson = TargetRenderer->Inspect()["volumetrics"];
        CHECK(VolumeJson["beam_method"].get<std::string>() == Case.Method);
        CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 1u);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        const Regions Luma = Measure(Image);
        const double Gain = Luma.Beam - ClearBeam;
        if (RaymarchGain == 0.0) {
            RaymarchGain = Gain;
        }
        INFO(
            Case.Method << ": beam " << Luma.Beam << " outside " << Luma.Outside << " clear " << ClearBeam
                        << " gain vs raymarch " << (Gain / std::max(RaymarchGain, 1e-6))
        );
        CHECK(Luma.Beam > ClearBeam + 0.05);
        CHECK(Luma.Outside < Luma.Beam * 0.6);
        // Same light, same medium: every method lands in the ray march's ballpark (they approximate the shadow and
        // the medium differently, so only gross errors fail).
        CHECK(Gain > RaymarchGain * 0.4);
        CHECK(Gain < RaymarchGain * 2.5);
    }

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
