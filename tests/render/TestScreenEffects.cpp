#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/Json.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 ImageWidth = 320;
constexpr u32 ImageHeight = 240;

[[nodiscard]] render::RenderScene MakeCubeScene() {
    render::RenderScene Scene{};
    Scene.Environment.SunIntensity = 3.2f;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = static_cast<f32>(ImageWidth) / static_cast<f32>(ImageHeight);
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;

    render::RenderObject Cube{};
    Cube.MeshKind = render::RenderMeshKind::Box;
    Cube.Scale = core::Vec3{1.6f, 1.6f, 1.6f};
    Cube.WorldPosition = core::WorldPosition64{0.0, 0.0, -3.0};
    Cube.Rotation = glm::angleAxis(0.6f, core::Vec3{0.0f, 1.0f, 0.0f});
    Scene.Objects.push_back(Cube);
    return Scene;
}

[[nodiscard]] render::ImageRgba8 Draw(render::Renderer& TargetRenderer, const render::RenderScene& Scene) {
    TargetRenderer.SetRenderScene(Scene);
    REQUIRE(TargetRenderer.RenderFrame(true));
    REQUIRE(TargetRenderer.RenderFrame(true));
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
    REQUIRE(Image.IsValid());
    return Image;
}

[[nodiscard]] double CornerLuma(const render::ImageRgba8& Image) {
    constexpr u32 Size = 24;
    return (test::MeanLuma(Image, 0, 0, Size, Size) + test::MeanLuma(Image, ImageWidth - Size, 0, ImageWidth, Size) +
            test::MeanLuma(Image, 0, ImageHeight - Size, Size, ImageHeight) +
            test::MeanLuma(Image, ImageWidth - Size, ImageHeight - Size, ImageWidth, ImageHeight)) /
        4.0;
}

[[nodiscard]] double CenterLuma(const render::ImageRgba8& Image) {
    constexpr u32 Half = 16;
    return test::MeanLuma(
        Image,
        (ImageWidth / 2u) - Half,
        (ImageHeight / 2u) - Half,
        (ImageWidth / 2u) + Half,
        (ImageHeight / 2u) + Half
    );
}

}  // namespace

TEST_CASE("Vignette darkens the corners, film grain changes every frame, both off by default", "[render][post]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = ImageWidth;
    Config.Height = ImageHeight;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping screen effects test");
    }

    const render::RenderScene Plain = MakeCubeScene();
    const render::ImageRgba8 PlainImage = Draw(TargetRenderer, Plain);

    render::RenderScene Vignette = Plain;
    Vignette.PostProcess.ScreenEffects.VignetteStrength = 0.6f;
    const render::ImageRgba8 VignetteImage = Draw(TargetRenderer, Vignette);
    INFO("Corner luma plain=" << CornerLuma(PlainImage) << " vignette=" << CornerLuma(VignetteImage));
    CHECK(CornerLuma(VignetteImage) < CornerLuma(PlainImage) * 0.75);
    CHECK(std::abs(CenterLuma(VignetteImage) - CenterLuma(PlainImage)) < 0.004);

    render::RenderScene Grain = Plain;
    Grain.PostProcess.ScreenEffects.FilmGrainStrength = 0.1f;
    const render::ImageRgba8 GrainImage = Draw(TargetRenderer, Grain);
    const render::ImageRgba8 NextGrainImage = Draw(TargetRenderer, Grain);
    const double GrainDifference = test::MeanAbsoluteDifference(GrainImage, PlainImage);
    INFO("Grain mean difference=" << GrainDifference);
    CHECK(GrainDifference > 0.005);
    CHECK(
        std::abs(
            test::MeanLuma(GrainImage, 0, 0, ImageWidth, ImageHeight) -
            test::MeanLuma(PlainImage, 0, 0, ImageWidth, ImageHeight)
        ) < 0.01
    );
    CHECK(test::MeanAbsoluteDifference(GrainImage, NextGrainImage) > 0.005);

    (void)test::SaveTestImage("screen_effects_plain", PlainImage);
    (void)test::SaveTestImage("screen_effects_vignette_0.6", VignetteImage);
    (void)test::SaveTestImage("screen_effects_grain_0.1", GrainImage);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
}

TEST_CASE("Auto exposure with a max of 0 EV keeps a dark room dark", "[render][post]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = ImageWidth;
    Config.Height = ImageHeight;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping dark exposure test");
    }

    render::RenderScene Dark = MakeCubeScene();
    Dark.Environment.SunIntensity = 0.05f;
    Dark.Environment.IblIntensity = 0.05f;
    Dark.PostProcess.AutoExposureEnabled = true;
    Dark.PostProcess.ForceInstantExposure = true;

    const render::ImageRgba8 Manual = [&] {
        render::RenderScene Scene = Dark;
        Scene.PostProcess.AutoExposureEnabled = false;
        return Draw(TargetRenderer, Scene);
    }();
    const render::ImageRgba8 Brightened = Draw(TargetRenderer, Dark);
    render::RenderScene Capped = Dark;
    Capped.PostProcess.AutoExposureMaxCompensationEv = 0.0f;
    const render::ImageRgba8 Kept = Draw(TargetRenderer, Capped);

    const double ManualLuma = test::MeanLuma(Manual, 0, 0, ImageWidth, ImageHeight);
    const double BrightenedLuma = test::MeanLuma(Brightened, 0, 0, ImageWidth, ImageHeight);
    const double KeptLuma = test::MeanLuma(Kept, 0, 0, ImageWidth, ImageHeight);
    INFO("Mean luma manual=" << ManualLuma << " auto max 2 EV=" << BrightenedLuma << " auto max 0 EV=" << KeptLuma);
    CHECK(BrightenedLuma > ManualLuma * 1.5);
    CHECK(KeptLuma <= ManualLuma + 0.004);

    (void)test::SaveTestImage("dark_exposure_auto_max_2ev", Brightened);
    (void)test::SaveTestImage("dark_exposure_auto_max_0ev", Kept);

    TargetRenderer.Shutdown();
}

TEST_CASE("Auto exposure makes up only its share of the gap to middle grey", "[render][post]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = ImageWidth;
    Config.Height = ImageHeight;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping exposure metering test");
    }

    render::RenderScene Dark = MakeCubeScene();
    Dark.Environment.SunIntensity = 0.05f;
    Dark.Environment.IblIntensity = 0.05f;
    Dark.PostProcess.AutoExposureEnabled = true;
    Dark.PostProcess.ForceInstantExposure = true;

    const auto LumaAt = [&](f32 LowFraction, f32 HighFraction, f32 CompensatedFraction) {
        render::RenderScene Scene = Dark;
        Scene.PostProcess.Advanced.ExposureMeteredLowFraction = LowFraction;
        Scene.PostProcess.Advanced.ExposureMeteredHighFraction = HighFraction;
        Scene.PostProcess.Advanced.ExposureCompensatedFraction = CompensatedFraction;
        Scene.PostProcess.Advanced.LocalExposureHighlightContrastScale = 1.0f;
        Scene.PostProcess.Advanced.LocalExposureShadowContrastScale = 1.0f;
        return test::MeanLuma(Draw(TargetRenderer, Scene), 0, 0, ImageWidth, ImageHeight);
    };
    render::RenderScene ManualScene = Dark;
    ManualScene.PostProcess.AutoExposureEnabled = false;
    const double ManualLuma = test::MeanLuma(Draw(TargetRenderer, ManualScene), 0, 0, ImageWidth, ImageHeight);

    const double NoneLuma = LumaAt(0.1f, 0.9f, 0.0f);
    const double HalfLuma = LumaAt(0.1f, 0.9f, 0.5f);
    const double FullLuma = LumaAt(0.1f, 0.9f, 1.0f);
    INFO("Mean luma manual=" << ManualLuma << " none=" << NoneLuma << " half=" << HalfLuma << " full=" << FullLuma);
    CHECK(std::abs(NoneLuma - ManualLuma) < 0.004);
    CHECK(HalfLuma > NoneLuma + 0.01);
    CHECK(FullLuma > HalfLuma + 0.01);

    Dark.PostProcess.Advanced.ExposureMinMeteredRatio = 0.0005f;
    Dark.PostProcess.AutoExposureMaxCompensationEv = 8.0f;
    const double DarkPixelsLuma = LumaAt(0.0f, 0.1f, 1.0f);
    const double BrightPixelsLuma = LumaAt(0.9f, 1.0f, 1.0f);
    INFO("Mean luma metering the darkest tenth=" << DarkPixelsLuma << " the brightest tenth=" << BrightPixelsLuma);
    CHECK(DarkPixelsLuma > BrightPixelsLuma + 0.01);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);

    TargetRenderer.Shutdown();
}

TEST_CASE("Local exposure brings dark areas up and leaves a fixed exposure alone", "[render][post]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = ImageWidth;
    Config.Height = ImageHeight;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping local exposure test");
    }

    const auto LumaAt = [&](bool AutoExposure, f32 ShadowContrastScale) {
        render::RenderScene Scene = MakeCubeScene();
        Scene.Environment.SunIntensity = 0.05f;
        Scene.Environment.IblIntensity = 0.05f;
        Scene.PostProcess.AutoExposureEnabled = AutoExposure;
        Scene.PostProcess.ForceInstantExposure = true;
        Scene.PostProcess.Advanced.ExposureCompensatedFraction = 0.0f;
        Scene.PostProcess.Advanced.LocalExposureHighlightContrastScale = 1.0f;
        Scene.PostProcess.Advanced.LocalExposureShadowContrastScale = ShadowContrastScale;
        return test::MeanLuma(Draw(TargetRenderer, Scene), 0, 0, ImageWidth, ImageHeight);
    };
    const double Off = LumaAt(true, 1.0f);
    const double Weak = LumaAt(true, 0.8f);
    const double Strong = LumaAt(true, 0.5f);
    INFO("Mean luma with shadow contrast 1=" << Off << " 0.8=" << Weak << " 0.5=" << Strong);
    CHECK(Weak > Off + 0.005);
    CHECK(Strong > Weak + 0.005);
    CHECK(std::abs(LumaAt(false, 0.5f) - LumaAt(false, 1.0f)) < 1e-6);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
}

TEST_CASE("The PostProcess component holds the exposure range and screen effects", "[render][runtime][post]") {
    const core::TypeDescriptor& Descriptor = render_extract::PostProcessComponent::DescribeType();
    render_extract::PostProcessComponent Post{};
    render::RenderPostProcessSettings Defaults{};
    Post.ApplyTo(Defaults);
    CHECK(Defaults.ScreenEffects.VignetteStrength == 0.0f);
    CHECK(Defaults.ScreenEffects.FilmGrainStrength == 0.0f);
    CHECK(Defaults.AutoExposureMinCompensationEv == render::RenderPostProcessSettings{}.AutoExposureMinCompensationEv);
    CHECK(Defaults.AutoExposureMaxCompensationEv == render::RenderPostProcessSettings{}.AutoExposureMaxCompensationEv);

    REQUIRE(Descriptor.PatchFromJson(
        &Post,
        core::Json{
            {"auto_exposure_min_compensation_ev", -1.0},
            {"auto_exposure_max_compensation_ev", 0.0},
            {"screen_effects_vignette_strength", 0.5},
            {"screen_effects_vignette_start_fraction", 0.2},
            {"screen_effects_film_grain_strength", 0.08}
        },
        core::FieldFilter::All
    ));
    render::RenderPostProcessSettings Applied{};
    Post.ApplyTo(Applied);
    CHECK(Applied.AutoExposureMinCompensationEv == -1.0f);
    CHECK(Applied.AutoExposureMaxCompensationEv == 0.0f);
    CHECK(Applied.ScreenEffects.VignetteStrength == 0.5f);
    CHECK(Applied.ScreenEffects.VignetteStartFraction == 0.2f);
    CHECK(Applied.ScreenEffects.FilmGrainStrength == 0.08f);

    CHECK_FALSE(
        Descriptor.PatchFromJson(&Post, core::Json{{"auto_exposure_min_compensation_ev", 0.5}}, core::FieldFilter::All)
    );
    CHECK_FALSE(
        Descriptor.PatchFromJson(&Post, core::Json{{"auto_exposure_max_compensation_ev", -0.5}}, core::FieldFilter::All)
    );
    CHECK_FALSE(
        Descriptor.PatchFromJson(&Post, core::Json{{"screen_effects_vignette_strength", 1.5}}, core::FieldFilter::All)
    );
    CHECK_FALSE(Descriptor.PatchFromJson(
        &Post,
        core::Json{{"screen_effects_film_grain_strength", -0.1}},
        core::FieldFilter::All
    ));
}
