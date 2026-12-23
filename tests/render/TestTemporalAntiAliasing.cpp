#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/Math.h"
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

[[nodiscard]] render::RenderScene MakeMovingBox(f32 BoxOffsetPixels, f32 PreviousBoxOffsetPixels) {
    render::RenderScene Scene = MakeStripedWall(0.0f);
    Scene.Objects.resize(1);

    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WorldPosition = core::WorldPosition64{BoxOffsetPixels * PixelSizeOnWallM(), 0.0, 0.0};
    Box.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 0.0f, 8.0f});
    Box.Scale = core::Vec3{0.8f, 1.6f, 0.001f};
    Box.TintColor = core::Vec4{0.8f, 0.8f, 0.8f, 1.0f};
    Box.HasPreviousTransform = true;
    Box.PreviousWorldPosition = core::WorldPosition64{PreviousBoxOffsetPixels * PixelSizeOnWallM(), 0.0, 0.0};
    Box.PreviousRotation = Box.Rotation;
    Box.PreviousScale = Box.Scale;
    Scene.Objects.push_back(Box);
    return Scene;
}

// How far the trailing edge of the box strays from a straight line, in pixels (root mean square over the rows).
[[nodiscard]] double TrailingEdgeRoughness(render::Renderer& TargetRenderer) {
    constexpr f32 PixelsPerFrame = 2.6f;
    constexpr u32 FrameCount = 40;
    f32 Offset = -60.0f;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        TargetRenderer.SetRenderScene(MakeMovingBox(Offset, Offset - PixelsPerFrame));
        REQUIRE(TargetRenderer.RenderFrame(true));
        Offset += PixelsPerFrame;
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));

    constexpr u32 RowCount = 60;
    constexpr u32 SearchPixels = 50;
    const u32 BoxCenterX = ImageWidth / 2u + static_cast<u32>(Offset - PixelsPerFrame);
    std::array<double, RowCount> EdgeX{};
    for (u32 Row = 0; Row < RowCount; ++Row) {
        const usize RowStart = usize{(ImageHeight - RowCount) / 2u + Row} * ImageWidth + BoxCenterX - SearchPixels;
        const double Wall = Image.Pixels[RowStart * 4u];
        const double Box = Image.Pixels[(RowStart + SearchPixels) * 4u];
        for (u32 X = 0; X < SearchPixels; ++X) {
            EdgeX[Row] += (Box - Image.Pixels[(RowStart + X) * 4u]) / (Box - Wall);
        }
    }

    constexpr double CenterRow = (RowCount - 1u) * 0.5;
    double MeanX = 0.0;
    double Slope = 0.0;
    double RowVariance = 0.0;
    for (u32 Row = 0; Row < RowCount; ++Row) {
        MeanX += EdgeX[Row] / RowCount;
        Slope += EdgeX[Row] * (Row - CenterRow);
        RowVariance += (Row - CenterRow) * (Row - CenterRow);
    }
    Slope /= RowVariance;
    double SumOfSquares = 0.0;
    for (u32 Row = 0; Row < RowCount; ++Row) {
        const double Error = EdgeX[Row] - MeanX - Slope * (Row - CenterRow);
        SumOfSquares += Error * Error;
    }
    return std::sqrt(SumOfSquares / RowCount);
}

}  // namespace

TEST_CASE("Temporal anti-aliasing keeps fine detail and smooth edges in motion", "[render][antialiasing]") {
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

    const double EdgeRoughness = TrailingEdgeRoughness(TargetRenderer);
    CAPTURE(EdgeRoughness);
    CHECK(EdgeRoughness < 0.13);
}
