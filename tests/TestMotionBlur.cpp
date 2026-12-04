#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"

using namespace plana;

namespace {

[[nodiscard]] bool GraphHasPass(const render::Renderer& TargetRenderer, std::string_view PassName) {
    const nlohmann::json GraphJson = TargetRenderer.GetLastRenderGraph().Inspect();
    if (!GraphJson.contains("scheduled_passes")) {
        return false;
    }
    for (const auto& PassEntry : GraphJson["scheduled_passes"]) {
        if (PassEntry.contains("name") && PassEntry["name"].get<std::string>() == PassName) {
            return true;
        }
    }
    return false;
}

// A checkered cube 3 m in front of the camera. PreviousOffsetX moves its previous-frame position sideways, which
// gives it screen motion without moving the camera.
[[nodiscard]] render::RenderScene MakeCubeScene(bool MotionBlur, f64 PreviousOffsetX) {
    render::RenderScene Scene{};
    Scene.UsePbrPipeline = true;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.MotionBlur.Enabled = MotionBlur;

    render::RenderObject Cube{};
    Cube.WorldPosition = core::WorldPosition64{0.0, 0.0, -3.0};
    Cube.Rotation = glm::angleAxis(0.6f, core::Vec3{0.0f, 1.0f, 0.0f});
    Cube.HasPreviousTransform = true;
    Cube.PreviousWorldPosition = core::WorldPosition64{PreviousOffsetX, 0.0, -3.0};
    Cube.PreviousRotation = Cube.Rotation;
    Scene.Objects.push_back(Cube);
    return Scene;
}

[[nodiscard]] render::ImageRgba8 RenderCube(render::Renderer& TargetRenderer, bool MotionBlur, f64 PreviousOffsetX) {
    TargetRenderer.SetRenderScene(MakeCubeScene(MotionBlur, PreviousOffsetX));
    // Two frames: the first settles the previous camera, the second is the one captured.
    REQUIRE(TargetRenderer.RenderFrame(true));
    REQUIRE(TargetRenderer.RenderFrame(true));
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
    return Image;
}

}  // namespace

TEST_CASE("Motion blur smears moving objects and leaves a still frame untouched", "[render][motionblur]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    if (!TargetRenderer.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping motion blur test");
    }

    // 1. Nothing moves: the pass runs but returns every pixel unchanged. Frame-indexed dithering in other passes can
    // still move a channel by one step between the two captures.
    const render::ImageRgba8 StillSharp = RenderCube(TargetRenderer, false, 0.0);
    CHECK_FALSE(GraphHasPass(TargetRenderer, "MotionBlurPass"));
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().MotionBlurRendered);
    const render::ImageRgba8 StillBlurred = RenderCube(TargetRenderer, true, 0.0);
    CHECK(GraphHasPass(TargetRenderer, "MotionBlurPass"));
    CHECK(TargetRenderer.GetLastFrameStats().MotionBlurRendered);
    const render::ImageDiffResult StillDiff = render::CompareGoldenImage(StillBlurred, StillSharp);
    INFO("Still RMSE=" << StillDiff.Rmse << " MaxDelta=" << static_cast<int>(StillDiff.MaxChannelDelta));
    CHECK(StillDiff.MaxChannelDelta <= 1u);
    CHECK(StillDiff.Rmse < 0.001);

    // 2. The cube moved 0.25 m sideways since the previous frame: blur changes the image.
    const render::ImageRgba8 MovingSharp = RenderCube(TargetRenderer, false, -0.25);
    const render::ImageRgba8 MovingBlurred = RenderCube(TargetRenderer, true, -0.25);
    (void)test::SaveTestImage("motion_blur_before", MovingSharp);
    (void)test::SaveTestImage("motion_blur_after", MovingBlurred);
    const render::ImageDiffResult MovingDiff = render::CompareGoldenImage(MovingBlurred, MovingSharp);
    INFO("Moving RMSE=" << MovingDiff.Rmse << " MaxDelta=" << static_cast<int>(MovingDiff.MaxChannelDelta));
    CHECK(MovingDiff.Rmse > 0.002);
    CHECK(MovingDiff.MaxChannelDelta > 24u);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Post-process profiles validate and apply motion blur settings", "[runtime][motionblur]") {
    runtime::PostProcessLookStore Post;
    std::string Error;
    REQUIRE(Post.PatchFromJson(
        nlohmann::json{
            {"profiles",
             {{"chase",
               {{"motion_blur_enabled", true},
                {"motion_blur_shutter_fraction", 0.25},
                {"motion_blur_max_radius_pixels", 32.0},
                {"motion_blur_sample_count", 16}}}}}
        },
        Error
    ));
    CHECK_FALSE(Post.GetProfile("default").MotionBlurEnabled);

    render::RenderPostProcessSettings Applied{};
    Post.GetProfile("chase").ApplyTo(Applied);
    CHECK(Applied.MotionBlur.Enabled);
    CHECK(Applied.MotionBlur.ShutterFraction == 0.25f);
    CHECK(Applied.MotionBlur.MaxBlurRadiusPixels == 32.0f);
    CHECK(Applied.MotionBlur.SampleCount == 16u);

    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"motion_blur_shutter_fraction", 1.5}}, Error));
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"motion_blur_max_radius_pixels", 0.5}}, Error));
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"motion_blur_sample_count", 1}}, Error));
}
