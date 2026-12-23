#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"

using namespace plana;

namespace {

constexpr u32 ImageWidth = 320;
constexpr u32 ImageHeight = 240;
constexpr f32 WallDistanceM = 3.0f;
constexpr f32 VerticalFovRadians = 1.0f;

[[nodiscard]] f32 PixelSizeOnWallM() {
    return 2.0f * WallDistanceM * std::tan(VerticalFovRadians * 0.5f) / static_cast<f32>(ImageHeight);
}

[[nodiscard]] render::RenderScene MakeStripedWall(f32 CameraOffsetPixels) {
    constexpr i32 StripeCount = 60;
    constexpr f32 StripePeriodPixels = 4.0f;

    render::RenderScene Scene{};
    Scene.Environment.SunIntensity = 3.2f;
    Scene.Camera.WorldOrigin = core::WorldPosition64{CameraOffsetPixels * PixelSizeOnWallM(), 0.0, WallDistanceM};
    Scene.Camera.Forward = core::Axis::Forward;
    Scene.Camera.FovYRadians = VerticalFovRadians;
    Scene.Camera.AspectRatio = static_cast<f32>(ImageWidth) / static_cast<f32>(ImageHeight);
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::Taa;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.VisualizationMode = static_cast<u32>(render::VisualizationMode::BaseColor);

    render::RenderObject Wall{};
    Wall.MeshKind = render::RenderMeshKind::Box;
    Wall.UseBindlessChecker = false;
    Wall.WorldPosition = core::WorldPosition64{0.0, 0.0, -0.01};
    Wall.Scale = core::Vec3{20.0f, 20.0f, 0.001f};
    Wall.TintColor = core::Vec4{0.1f, 0.1f, 0.1f, 1.0f};
    Scene.Objects.push_back(Wall);

    const f32 PeriodM = StripePeriodPixels * PixelSizeOnWallM();
    for (i32 Stripe = 0; Stripe < StripeCount; ++Stripe) {
        render::RenderObject Box{};
        Box.MeshKind = render::RenderMeshKind::Box;
        Box.UseBindlessChecker = false;
        Box.WorldPosition = core::WorldPosition64{
            (static_cast<f32>(Stripe) - static_cast<f32>(StripeCount) * 0.5f) * PeriodM,
            0.0,
            0.0
        };
        Box.Scale = core::Vec3{PeriodM * 0.5f, 2.0f, 0.001f};
        Box.TintColor = core::Vec4{0.8f, 0.8f, 0.8f, 1.0f};
        Scene.Objects.push_back(Box);
    }
    return Scene;
}

[[nodiscard]] double StripeContrast(render::Renderer& TargetRenderer, f32 PixelsPerFrame) {
    constexpr u32 FrameCount = 48;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        TargetRenderer.SetRenderScene(MakeStripedWall(PixelsPerFrame * static_cast<f32>(Frame)));
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));

    constexpr u32 MarginPixels = 80;
    double Sum = 0.0;
    double SumOfSquares = 0.0;
    for (u32 X = MarginPixels; X < ImageWidth - MarginPixels; ++X) {
        const double Value = Image.Pixels[(usize{ImageHeight / 2u} * ImageWidth + X) * 4u];
        Sum += Value;
        SumOfSquares += Value * Value;
    }
    constexpr double Count = ImageWidth - 2u * MarginPixels;
    return std::sqrt(SumOfSquares / Count - (Sum / Count) * (Sum / Count));
}

}  // namespace

TEST_CASE("Temporal anti-aliasing keeps fine detail while the camera moves", "[render][antialiasing]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = ImageWidth;
    Config.Height = ImageHeight;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping temporal anti-aliasing test");
    }

    const double Still = StripeContrast(TargetRenderer, 0.0f);
    const double Moving = StripeContrast(TargetRenderer, 0.37f);
    CAPTURE(Still, Moving);
    REQUIRE(Still > 20.0);
    CHECK(Moving > Still * 0.8);
}
