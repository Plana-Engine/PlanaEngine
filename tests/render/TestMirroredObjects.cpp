#include <catch2/catch_test_macros.hpp>
#include <format>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Math.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

TEST_CASE("A mirrored object shows its outside", "[render][mesh]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 160;
    Config.Height = 120;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping mirrored object test");
    }

    // A box looks the same in a mirror, so every one of these has to draw the picture of the plain box.
    render::RenderObject Plain{};
    Plain.MeshKind = render::RenderMeshKind::Box;
    Plain.UseBindlessChecker = false;
    Plain.WorldPosition = core::WorldPosition64{0.0, 0.0, -4.0};
    Plain.Scale = core::Vec3{1.5f, 1.5f, 1.5f};
    render::RenderObject MirroredByScale = Plain;
    MirroredByScale.Scale.x = -1.5f;
    render::RenderObject MirroredByNode = Plain;
    MirroredByNode.HasLocalMatrix = true;
    MirroredByNode.LocalMatrix = glm::scale(core::Mat4{1.0f}, core::Vec3{-1.0f, 1.0f, 1.0f});
    render::RenderObject MirroredTwice = MirroredByNode;
    MirroredTwice.Scale.x = -1.5f;

    for (const render::VisualizationMode Mode :
         {render::VisualizationMode::SceneDepth,
          render::VisualizationMode::WorldNormal,
          render::VisualizationMode::Lit}) {
        const auto Render = [&](const render::RenderObject& Object) {
            render::RenderScene Scene{};
            Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
            Scene.Camera.Forward = core::Axis::Forward;
            Scene.Environment.SunIntensity = 3.0f;
            Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
            Scene.PostProcess.AutoExposureEnabled = false;
            Scene.PostProcess.VisualizationMode = Mode;
            Scene.Objects = {Object};
            for (u32 Frame = 0; Frame < 3u; ++Frame) {
                TargetRenderer.SetRenderScene(Scene);
                REQUIRE(TargetRenderer.RenderFrame(true));
            }
            render::ImageRgba8 Image{};
            REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
            return Image;
        };
        const render::ImageRgba8 Expected = Render(Plain);
        INFO("view mode " << core::EnumName(Mode));
        const render::ImageRgba8 Mirrored = Render(MirroredByScale);
        plana::test::SaveTestImage(std::format("mirrored_box_{}", core::EnumName(Mode)), Mirrored);
        CHECK(plana::test::MeanAbsoluteDifference(Expected, Mirrored) < 0.002);
        CHECK(plana::test::MeanAbsoluteDifference(Expected, Render(MirroredByNode)) < 0.002);
        CHECK(plana::test::MeanAbsoluteDifference(Expected, Render(MirroredTwice)) < 0.002);
    }

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}
