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

// A sunlit cube 3 m in front of the camera over the sky, with manual exposure unless the caller turns auto on.
[[nodiscard]] render::RenderScene MakeCubeScene() {
    render::RenderScene Scene{};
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
    // Inside the start distance the frame is untouched.
    CHECK(std::abs(CenterLuma(VignetteImage) - CenterLuma(PlainImage)) < 0.004);

    render::RenderScene Grain = Plain;
    Grain.PostProcess.ScreenEffects.FilmGrainStrength = 0.1f;
    const render::ImageRgba8 GrainImage = Draw(TargetRenderer, Grain);
    const render::ImageRgba8 NextGrainImage = Draw(TargetRenderer, Grain);
    const double GrainDifference = test::MeanAbsoluteDifference(GrainImage, PlainImage);
    INFO("Grain mean difference=" << GrainDifference);
    CHECK(GrainDifference > 0.005);
    // Zero-mean noise: the frame keeps its brightness.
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

    // A dim scene that metering would brighten by several stops.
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
    // Never brighter than the camera's own exposure.
    CHECK(KeptLuma <= ManualLuma + 0.004);

    (void)test::SaveTestImage("dark_exposure_auto_max_2ev", Brightened);
    (void)test::SaveTestImage("dark_exposure_auto_max_0ev", Kept);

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
            {"vignette_strength", 0.5},
            {"vignette_start_fraction", 0.2},
            {"film_grain_strength", 0.08}
        }
    ));
    render::RenderPostProcessSettings Applied{};
    Post.ApplyTo(Applied);
    CHECK(Applied.AutoExposureMinCompensationEv == -1.0f);
    CHECK(Applied.AutoExposureMaxCompensationEv == 0.0f);
    CHECK(Applied.ScreenEffects.VignetteStrength == 0.5f);
    CHECK(Applied.ScreenEffects.VignetteStartFraction == 0.2f);
    CHECK(Applied.ScreenEffects.FilmGrainStrength == 0.08f);

    // The ranges keep Min at or below 0 and Max at or above it, so they never cross.
    CHECK_FALSE(Descriptor.PatchFromJson(&Post, core::Json{{"auto_exposure_min_compensation_ev", 0.5}}));
    CHECK_FALSE(Descriptor.PatchFromJson(&Post, core::Json{{"auto_exposure_max_compensation_ev", -0.5}}));
    CHECK_FALSE(Descriptor.PatchFromJson(&Post, core::Json{{"vignette_strength", 1.5}}));
    CHECK_FALSE(Descriptor.PatchFromJson(&Post, core::Json{{"film_grain_strength", -0.1}}));
}
