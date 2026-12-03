#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "TestGpu.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"

namespace {

std::filesystem::path GetGoldenDir() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE(
    "M3 glTF 2.0 Bindless PBR, Split-Sum IBL, 4-Cascade CSM, PostFX, and Golden Diff",
    "[render][pbr][golden][m3]"
) {
    plana::runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m3-pbr-test";
    Cfg.Mode = plana::runtime::RuntimeMode::Headless;
    Cfg.Graphics = plana::runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "engine://scenes/m3_pbr_showcase.scene.json";
    Cfg.Window.Width = 320;
    Cfg.Window.Height = 240;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Cfg)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless PBR golden test");
    }

    // 1. Step frames and verify async streaming / RenderGraph v2 passes execute without stalls
    REQUIRE(Engine.StepFrames(4) == 4);

    plana::render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);
    const nlohmann::json GraphJson = Ren->GetLastRenderGraph().Inspect();
    REQUIRE(GraphJson.contains("scheduled_passes"));
    REQUIRE(GraphJson["scheduled_passes"].size() >= 9u);

    const auto& LastStats = Ren->GetLastFrameStats();
    REQUIRE(LastStats.ShadowCascadesRendered == 4u);
    REQUIRE(LastStats.InstancesSubmitted >= 5u);

    // 2. Capture 320x240 frame and compare against committed M3 Golden PNG (SSIM / RMSE)
    plana::render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    REQUIRE(Captured.Width == 320);
    REQUIRE(Captured.Height == 240);

    const std::filesystem::path GoldenPath = GetGoldenDir() / "m3_gltf_pbr_csm_320x240.png";
    REQUIRE(std::filesystem::exists(GoldenPath));

    plana::render::ImageRgba8 Expected{};
    REQUIRE(plana::render::LoadPng(GoldenPath.string(), Expected));

    plana::render::GoldenDiffThresholds Thresholds{};
    Thresholds.MaxRmse = 0.02;
    Thresholds.MinSsim = 0.985;
    const plana::render::ImageDiffResult Diff = plana::render::CompareGoldenImage(Captured, Expected, Thresholds);
    INFO("M3 PBR Golden RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
    REQUIRE(Diff.Passed);

    // 3. Exercise interchangeable Tone Mappers, RenderDebugView enum, and AA color consistency
    const auto ComputeMeanRgb = [](const plana::render::ImageRgba8& Img, bool& OutAllOpaque) {
        OutAllOpaque = true;
        double Sum = 0.0;
        const std::size_t PixelCount = static_cast<std::size_t>(Img.Width) * Img.Height;
        for (std::size_t Idx = 0; Idx < PixelCount; ++Idx) {
            Sum += static_cast<double>(Img.Pixels[Idx * 4u + 0u]) + static_cast<double>(Img.Pixels[Idx * 4u + 1u]) +
                static_cast<double>(Img.Pixels[Idx * 4u + 2u]);
            if (Img.Pixels[Idx * 4u + 3u] != 255u) {
                OutAllOpaque = false;
            }
        }
        return Sum / static_cast<double>(PixelCount * 3u);
    };

    std::string PatchErr;
    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"tone_mapper", "Aces"},
            {"anti_aliasing", "None"},
            {"auto_exposure_enabled", false},
            {"exposure_compensation_ev", 0.0f},
            {"render_debug_view", "Lit"},
        },
        PatchErr
    ));
    plana::render::ImageRgba8 ImgNone{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ImgNone, true));
    bool OpaqueNone = false;
    const double MeanNone = ComputeMeanRgb(ImgNone, OpaqueNone);
    REQUIRE(OpaqueNone);

    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"anti_aliasing", "Fxaa"}}, PatchErr));
    plana::render::ImageRgba8 ImgFxaa{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ImgFxaa, true));
    bool OpaqueFxaa = false;
    const double MeanFxaa = ComputeMeanRgb(ImgFxaa, OpaqueFxaa);
    REQUIRE(OpaqueFxaa);

    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"anti_aliasing", "Taa"}}, PatchErr));
    REQUIRE(Engine.StepFrames(3) == 3);
    plana::render::ImageRgba8 ImgTaa{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ImgTaa, true));
    bool OpaqueTaa = false;
    const double MeanTaa = ComputeMeanRgb(ImgTaa, OpaqueTaa);
    REQUIRE(OpaqueTaa);

    // None, FXAA, and TAA must preserve identical overall scene brightness/tint (within 2/255)
    REQUIRE(std::abs(MeanNone - MeanFxaa) < 2.0);
    REQUIRE(std::abs(MeanNone - MeanTaa) < 2.0);

    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"tone_mapper", "Agx"},
            {"render_debug_view", "WorldNormal"},
        },
        PatchErr
    ));
    REQUIRE(Engine.StepFrames(2) == 2);

    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"tone_mapper", "Neutral"},
            {"anti_aliasing", "None"},
            {"auto_exposure_enabled", true},
            {"render_debug_view", "Lit"},
        },
        PatchErr
    ));
    REQUIRE(Engine.StepFrames(2) == 2);

    const plana::rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    INFO("Validation Errors=" << Val.ErrorCount << " Warnings=" << Val.WarningCount);
    REQUIRE(Val.ErrorCount == 0);
    REQUIRE(Val.WarningCount == 0);

    Engine.Shutdown();
}
