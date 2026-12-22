#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

[[nodiscard]] render::RenderScene MakeCubeScene(bool MotionBlur, f64 PreviousOffsetX) {
    render::RenderScene Scene{};
    Scene.Environment.SunIntensity = 3.2f;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.MotionBlur.Enabled = MotionBlur;

    render::RenderObject Cube{};
    Cube.MeshKind = render::RenderMeshKind::Box;
    Cube.Scale = core::Vec3{1.6f, 1.6f, 1.6f};
    Cube.WorldPosition = core::WorldPosition64{0.0, 0.0, -3.0};
    Cube.Rotation = glm::angleAxis(0.6f, core::Vec3{0.0f, 1.0f, 0.0f});
    Cube.HasPreviousTransform = true;
    Cube.PreviousWorldPosition = core::WorldPosition64{PreviousOffsetX, 0.0, -3.0};
    Cube.PreviousRotation = Cube.Rotation;
    Cube.PreviousScale = Cube.Scale;
    Scene.Objects.push_back(Cube);
    return Scene;
}

[[nodiscard]] render::ImageRgba8 RenderCube(render::Renderer& TargetRenderer, bool MotionBlur, f64 PreviousOffsetX) {
    TargetRenderer.SetRenderScene(MakeCubeScene(MotionBlur, PreviousOffsetX));
    REQUIRE(TargetRenderer.RenderFrame(true));
    REQUIRE(TargetRenderer.RenderFrame(true));
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
    return Image;
}

}  // namespace

TEST_CASE("Motion blur smears moving objects and leaves a still frame untouched", "[render][motionblur]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping motion blur test");
    }

    const render::ImageRgba8 StillSharp = RenderCube(TargetRenderer, false, 0.0);
    CHECK_FALSE(plana::test::GraphHasPass(TargetRenderer, "MotionBlurPass"));
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().MotionBlurRendered);
    const render::ImageRgba8 StillBlurred = RenderCube(TargetRenderer, true, 0.0);
    CHECK(plana::test::GraphHasPass(TargetRenderer, "MotionBlurPass"));
    CHECK(TargetRenderer.GetLastFrameStats().MotionBlurRendered);
    const render::ImageDiffResult StillDiff = render::CompareGoldenImage(StillBlurred, StillSharp);
    INFO("Still RMSE=" << StillDiff.Rmse << " MaxDelta=" << static_cast<i32>(StillDiff.MaxChannelDelta));
    CHECK(StillDiff.MaxChannelDelta <= 1u);
    CHECK(StillDiff.Rmse < 0.001);

    const render::ImageRgba8 MovingSharp = RenderCube(TargetRenderer, false, -0.25);
    const render::ImageRgba8 MovingBlurred = RenderCube(TargetRenderer, true, -0.25);
    (void)test::SaveTestImage("motion_blur_before", MovingSharp);
    (void)test::SaveTestImage("motion_blur_after", MovingBlurred);
    const render::ImageDiffResult MovingDiff = render::CompareGoldenImage(MovingBlurred, MovingSharp);
    INFO("Moving RMSE=" << MovingDiff.Rmse << " MaxDelta=" << static_cast<i32>(MovingDiff.MaxChannelDelta));
    CHECK(MovingDiff.Rmse > 0.002);
    CHECK(MovingDiff.MaxChannelDelta > 24u);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
}

TEST_CASE("The PostProcess component validates and applies motion blur settings", "[render][runtime][motionblur]") {
    const core::TypeDescriptor& Descriptor = render_extract::PostProcessComponent::DescribeType();
    render_extract::PostProcessComponent Post{};
    CHECK_FALSE(Post.MotionBlur.Enabled);
    REQUIRE(Descriptor.PatchFromJson(
        &Post,
        core::Json{
            {"motion_blur_enabled", true},
            {"motion_blur_shutter_fraction", 0.25},
            {"motion_blur_max_radius_pixels", 32.0},
            {"motion_blur_sample_count", 16},
        },
        core::FieldFilter::All
    ));

    render::RenderPostProcessSettings Applied{};
    Post.ApplyTo(Applied);
    CHECK(Applied.MotionBlur.Enabled);
    CHECK(Applied.MotionBlur.ShutterFraction == 0.25f);
    CHECK(Applied.MotionBlur.MaxRadiusPixels == 32.0f);
    CHECK(Applied.MotionBlur.SampleCount == 16u);

    CHECK_FALSE(
        Descriptor.PatchFromJson(&Post, core::Json{{"motion_blur_shutter_fraction", 1.5}}, core::FieldFilter::All)
    );
    CHECK_FALSE(
        Descriptor.PatchFromJson(&Post, core::Json{{"motion_blur_max_radius_pixels", 0.5}}, core::FieldFilter::All)
    );
    CHECK_FALSE(Descriptor.PatchFromJson(&Post, core::Json{{"motion_blur_sample_count", 1}}, core::FieldFilter::All));
}
