#include <catch2/catch_test_macros.hpp>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 HiddenBoxCount = 30u;

[[nodiscard]] render::RenderObject MakeBox(core::Vec3 Center, core::Vec3 Size, core::Vec4 Tint) {
    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Box.Scale = Size;
    Box.TintColor = Tint;
    return Box;
}

// Camera at the origin looking down -Z. With the wall, a 10 x 10 m slab 3 m away fills the view and hides the grid
// of small boxes behind it; one box in front of the wall stays visible.
[[nodiscard]] render::RenderScene MakeWallScene(bool WithWall, bool OcclusionCulling) {
    render::RenderScene Scene{};
    Scene.UsePbrPipeline = true;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.OcclusionCullingEnabled = OcclusionCulling;
    if (WithWall) {
        Scene.Objects.push_back(MakeBox({0.0f, 0.0f, -3.0f}, {10.0f, 10.0f, 0.2f}, {0.6f, 0.6f, 0.6f, 1.0f}));
    }
    Scene.Objects.push_back(MakeBox({0.6f, -0.4f, -2.0f}, {0.3f, 0.3f, 0.3f}, {0.9f, 0.3f, 0.2f, 1.0f}));
    for (u32 Index = 0; Index < HiddenBoxCount; ++Index) {
        const u32 Column = Index % 6u;
        const u32 Row = Index / 6u;
        const f32 X = -1.25f + 0.5f * static_cast<f32>(Column);
        const f32 Y = -1.0f + 0.5f * static_cast<f32>(Row);
        const f32 Z = -6.0f - static_cast<f32>(Index % 4u);
        Scene.Objects.push_back(MakeBox({X, Y, Z}, {0.3f, 0.3f, 0.3f}, {0.2f, 0.5f, 0.9f, 1.0f}));
    }
    return Scene;
}

[[nodiscard]] render::ImageRgba8 RenderFrames(render::Renderer& TargetRenderer, u32 FrameCount) {
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
    return Image;
}

}  // namespace

TEST_CASE("Depth pyramid occlusion culling skips hidden objects without changing the image", "[render][occlusion]") {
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
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping occlusion culling test");
    }

    // 1. Behind the wall: the boxes are culled, and the frame matches the one drawn without occlusion culling.
    TargetRenderer.SetRenderScene(MakeWallScene(true, false));
    const render::ImageRgba8 WallReference = RenderFrames(TargetRenderer, 2u);
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().OcclusionCullingRan);

    TargetRenderer.SetRenderScene(MakeWallScene(true, true));
    const render::ImageRgba8 WallCulled = RenderFrames(TargetRenderer, 4u);
    const render::RenderFrameStats& WallStats = TargetRenderer.GetLastFrameStats();
    CHECK(WallStats.OcclusionCullingRan);
    CHECK(WallStats.OcclusionCulledInstances >= HiddenBoxCount);
    const render::ImageDiffResult WallDiff = render::CompareGoldenImage(WallCulled, WallReference);
    INFO("wall RMSE=" << WallDiff.Rmse << " MaxDelta=" << static_cast<int>(WallDiff.MaxChannelDelta));
    CHECK(WallDiff.MaxChannelDelta <= 1u);

    // 2. The wall disappears: last frame's visibility says the boxes are hidden, so only the late phase can draw
    // them. They must show up in this very frame.
    TargetRenderer.SetRenderScene(MakeWallScene(false, true));
    const render::ImageRgba8 OpenCulled = RenderFrames(TargetRenderer, 1u);
    TargetRenderer.SetRenderScene(MakeWallScene(false, false));
    const render::ImageRgba8 OpenReference = RenderFrames(TargetRenderer, 1u);
    const render::ImageDiffResult OpenDiff = render::CompareGoldenImage(OpenCulled, OpenReference);
    INFO("open RMSE=" << OpenDiff.Rmse << " MaxDelta=" << static_cast<int>(OpenDiff.MaxChannelDelta));
    CHECK(OpenDiff.MaxChannelDelta <= 1u);
    // And the open scene really differs from the walled one (the boxes are on screen).
    CHECK(render::CompareGoldenImage(OpenReference, WallReference).MaxChannelDelta > 24u);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
