#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/Math.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render/ShaderInterop.h"

using namespace plana;

namespace {

constexpr u32 ImageWidth = 320;
constexpr u32 ImageHeight = 240;
constexpr f32 WallDistanceM = 3.0f;
constexpr f32 VerticalFovRadians = 1.0f;

[[nodiscard]] f32 PixelSizeOnWallM() {
    return 2.0f * WallDistanceM * std::tan(VerticalFovRadians * 0.5f) / static_cast<f32>(ImageHeight);
}

[[nodiscard]] render::RenderScene MakeStripedWall(f32 StripePeriodPixels, f32 CameraOffsetPixels) {
    constexpr i32 StripeCount = 60;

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

struct StripeView {
    double MeanLight = 0.0;
    double Contrast = 0.0;
    i32 Darkest = 255;
    i32 Brightest = 0;
};

[[nodiscard]] StripeView MeasureMiddleRow(render::Renderer& TargetRenderer) {
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));

    constexpr u32 MarginPixels = 80;
    StripeView View{};
    double Sum = 0.0;
    double SumOfSquares = 0.0;
    double SumOfLight = 0.0;
    for (u32 X = MarginPixels; X < ImageWidth - MarginPixels; ++X) {
        const u8 Value = Image.Pixels[(usize{ImageHeight / 2u} * ImageWidth + X) * 4u];
        View.Darkest = std::min(View.Darkest, i32{Value});
        View.Brightest = std::max(View.Brightest, i32{Value});
        Sum += Value;
        SumOfSquares += static_cast<double>(Value) * Value;
        SumOfLight += std::pow(Value / 255.0, 2.2);
    }
    constexpr double Count = ImageWidth - 2u * MarginPixels;
    View.MeanLight = SumOfLight / Count;
    View.Contrast = std::sqrt(SumOfSquares / Count - (Sum / Count) * (Sum / Count));
    return View;
}

[[nodiscard]] StripeView RenderStripes(render::Renderer& TargetRenderer, f32 StripePeriodPixels, f32 PixelsPerFrame) {
    constexpr u32 FrameCount = 48;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        TargetRenderer.SetRenderScene(MakeStripedWall(StripePeriodPixels, PixelsPerFrame * static_cast<f32>(Frame)));
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    return MeasureMiddleRow(TargetRenderer);
}

[[nodiscard]] double RenderCheckerContrast(render::Renderer& TargetRenderer, f32 SquarePixels) {
    constexpr u32 FrameCount = 24;
    render::RenderScene Scene = MakeStripedWall(4.0f, 0.0f);
    Scene.Objects.resize(1);
    render::RenderObject& Wall = Scene.Objects[0];
    Wall.UseBindlessChecker = true;
    Wall.TintColor = core::Vec4{1.0f};
    Wall.UvScale =
        core::Vec2{Wall.Scale.x / (SquarePixels * PixelSizeOnWallM() * render::interop::CheckerSquaresPerUv)};
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    return MeasureMiddleRow(TargetRenderer).Contrast;
}

[[nodiscard]] render::RenderScene MakeMovingBox(f32 BoxOffsetPixels, f32 PreviousBoxOffsetPixels) {
    render::RenderScene Scene = MakeStripedWall(4.0f, 0.0f);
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
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));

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

[[nodiscard]] render::RenderScene MakeThinLine(f32 CameraOffsetPixels, f32 Brightness) {
    render::RenderScene Scene = MakeStripedWall(4.0f, CameraOffsetPixels);
    Scene.Objects.resize(1);
    Scene.Objects[0].TintColor = core::Vec4{core::Vec3{0.1f * Brightness}, 1.0f};

    render::RenderObject Line{};
    Line.MeshKind = render::RenderMeshKind::Box;
    Line.UseBindlessChecker = false;
    Line.WorldPosition = core::WorldPosition64{0.0, 0.0, 0.0};
    Line.Scale = core::Vec3{0.3f * PixelSizeOnWallM(), 2.0f, 0.001f};
    Line.TintColor = core::Vec4{core::Vec3{0.8f * Brightness}, 1.0f};
    Scene.Objects.push_back(Line);
    return Scene;
}

// How bright the line is over the wall, summed over the pixels across it.
[[nodiscard]] double RenderThinLine(render::Renderer& TargetRenderer, f32 CameraOffsetPixels, f32 Brightness) {
    TargetRenderer.SetRenderScene(MakeThinLine(CameraOffsetPixels, Brightness));
    REQUIRE(TargetRenderer.RenderFrame(true));
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    const usize RowStart = usize{ImageHeight / 2u} * ImageWidth;
    const double Wall = Image.Pixels[(RowStart + 20u) * 4u];
    double Sum = 0.0;
    for (u32 X = ImageWidth / 2u - 20u; X < ImageWidth / 2u + 20u; ++X) {
        Sum += Image.Pixels[(RowStart + X) * 4u] - Wall;
    }
    return Sum;
}

// How many pixels visibly change from frame to frame while the camera stands still in front of slanted lines one or two
// pixels wide.
[[nodiscard]] u32 CountFlickeringPixelsOfSlantedLines(render::Renderer& TargetRenderer) {
    constexpr u32 SettleFrames = 48;
    constexpr u32 WatchedFrames = 16;
    constexpr i32 VisibleChange = 12;
    render::RenderScene Scene = MakeThinLine(0.0f, 1.0f);
    render::RenderObject Line = Scene.Objects.back();
    Scene.Objects.pop_back();
    Line.Scale.x = 1.5f * PixelSizeOnWallM();
    for (const f32 SlantDeg : {5.0f, 17.0f, 35.0f, 86.0f}) {
        Line.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 0.0f, SlantDeg});
        Line.PreviousRotation = Line.Rotation;
        Scene.Objects.push_back(Line);
    }
    std::vector<u8> Darkest(usize{ImageWidth} * ImageHeight, 255);
    std::vector<u8> Brightest(usize{ImageWidth} * ImageHeight, 0);
    for (u32 Frame = 0; Frame < SettleFrames + WatchedFrames; ++Frame) {
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
        if (Frame < SettleFrames) {
            continue;
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        for (usize Pixel = 0; Pixel < Darkest.size(); ++Pixel) {
            Darkest[Pixel] = std::min(Darkest[Pixel], Image.Pixels[Pixel * 4u]);
            Brightest[Pixel] = std::max(Brightest[Pixel], Image.Pixels[Pixel * 4u]);
        }
    }
    u32 Count = 0;
    for (usize Pixel = 0; Pixel < Darkest.size(); ++Pixel) {
        Count += Brightest[Pixel] - Darkest[Pixel] > VisibleChange ? 1u : 0u;
    }
    return Count;
}

constexpr f32 GratingPeriodPixels = 3.3f;
constexpr f32 GratingBarPixels = 0.3f;
constexpr f32 GratingBarTint = 0.2f;
constexpr f32 GratingWallTint = 0.005f;

// Bars thinner than a pixel, well in front of a dark wall, seen from a camera that moves.
[[nodiscard]] double RenderGratingLight(render::Renderer& TargetRenderer) {
    constexpr u32 FrameCount = 48;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        render::RenderScene Scene = MakeStripedWall(GratingPeriodPixels, 0.4f * static_cast<f32>(Frame));
        Scene.Objects[0].WorldPosition = core::WorldPosition64{0.0, 0.0, -0.2};
        Scene.Objects[0].TintColor = core::Vec4{core::Vec3{GratingWallTint}, 1.0f};
        for (usize Bar = 1; Bar < Scene.Objects.size(); ++Bar) {
            Scene.Objects[Bar].Scale.x = GratingBarPixels * PixelSizeOnWallM();
            Scene.Objects[Bar].TintColor = core::Vec4{core::Vec3{GratingBarTint}, 1.0f};
        }
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    return MeasureMiddleRow(TargetRenderer).MeanLight;
}

// A plain wall that sends as much light as the bars and the wall between them together.
[[nodiscard]] double RenderEqualWallLight(render::Renderer& TargetRenderer) {
    constexpr f32 BarShare = GratingBarPixels / GratingPeriodPixels;
    render::RenderScene Scene = MakeStripedWall(GratingPeriodPixels, 0.0f);
    Scene.Objects.resize(1);
    Scene.Objects[0].TintColor =
        core::Vec4{core::Vec3{GratingBarTint * BarShare + GratingWallTint * (1.0f - BarShare)}, 1.0f};
    for (u32 Frame = 0; Frame < 8; ++Frame) {
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    return MeasureMiddleRow(TargetRenderer).MeanLight;
}

}  // namespace

TEST_CASE("Temporal anti-aliasing keeps fine detail and clean edges in motion", "[render][antialiasing]") {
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

    {
        const double Fine = RenderCheckerContrast(TargetRenderer, 1.25f);
        const double Coarse = RenderCheckerContrast(TargetRenderer, 16.0f);
        CAPTURE(Fine, Coarse);
        CHECK(Fine > Coarse * 0.38);
    }
    {
        // Half a pixel a frame is the step that blurs a resampled history the most.
        const StripeView Still = RenderStripes(TargetRenderer, 4.0f, 0.0f);
        const StripeView Moving = RenderStripes(TargetRenderer, 4.0f, 0.5f);
        CAPTURE(Still.Contrast, Moving.Contrast);
        REQUIRE(Still.Contrast > 20.0);
        CHECK(Moving.Contrast > Still.Contrast * 0.6);
    }
    {
        const StripeView Still = RenderStripes(TargetRenderer, 6.0f, 0.0f);
        const StripeView Moving = RenderStripes(TargetRenderer, 6.0f, 0.37f);
        CAPTURE(Still.Darkest, Moving.Darkest, Still.Brightest, Moving.Brightest);
        CHECK(Moving.Darkest >= Still.Darkest - 2);
        CHECK(Moving.Brightest <= Still.Brightest + 2);
    }
    {
        const double Grating = RenderGratingLight(TargetRenderer);
        const double Wall = RenderEqualWallLight(TargetRenderer);
        CAPTURE(Grating, Wall);
        CHECK(Grating > Wall * 0.8);
        CHECK(Grating < Wall * 1.2);
    }

    const double EdgeRoughness = TrailingEdgeRoughness(TargetRenderer);
    CAPTURE(EdgeRoughness);
    CHECK(EdgeRoughness < 0.13);

    {
        // The line is thinner than a pixel, so most frames miss it.
        double Faintest = 1e9;
        double Strongest = 0.0;
        f32 Offset = 0.0f;
        for (u32 Frame = 0; Frame < 64; ++Frame) {
            const double Line = RenderThinLine(TargetRenderer, Offset, 1.0f);
            Offset += 0.05f;
            if (Frame >= 32) {
                Faintest = std::min(Faintest, Line);
                Strongest = std::max(Strongest, Line);
            }
        }
        double Darkened = 0.0;
        for (u32 Frame = 0; Frame < 3; ++Frame) {
            Darkened = RenderThinLine(TargetRenderer, Offset, 0.1f);
        }
        CAPTURE(Faintest, Strongest, Darkened);
        CHECK(Faintest > Strongest * 0.2);
        CHECK(Darkened < Strongest * 0.5);
    }
    {
        const u32 Flickering = CountFlickeringPixelsOfSlantedLines(TargetRenderer);
        CAPTURE(Flickering);
        CHECK(Flickering < 300u);
    }
}
