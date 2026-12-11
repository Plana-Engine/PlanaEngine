#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdlib>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/core/UiDrawList.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"

using namespace plana;

namespace {

constexpr u32 Width = 320;
constexpr u32 Height = 240;

// Packed colors: R in the low byte.
constexpr u32 Red = 0xFF2020E0u;
constexpr u32 Blue = 0xFFE03020u;
constexpr u32 White = 0xFFFFFFFFu;
constexpr u32 Green = 0xFF20C020u;
constexpr u32 Yellow = 0xFF20E0E0u;
constexpr u32 Magenta = 0xFFE020E0u;

core::UiDrawList MakeShapes() {
    core::UiDrawList List{};
    List.DisplayWidth = Width;
    List.DisplayHeight = Height;
    // Rounded rectangle.
    List.AddRect(
        core::UiRectDrawOptions{
            .Rect = {.Min = {16.0f, 16.0f}, .Size = {96.0f, 64.0f}, .CornerRadii = core::Vec4{24.0f}},
            .FillColorRgba8 = Red,
        }
    );
    // Border.
    List.AddRect(
        core::UiRectDrawOptions{
            .Rect =
                {.Min = {128.0f, 16.0f},
                 .Size = {96.0f, 64.0f},
                 .CornerRadii = core::Vec4{8.0f},
                 .BorderWidth = 6.0f,
                 .BorderColorRgba8 = White},
            .FillColorRgba8 = Blue,
        }
    );
    // Horizontal gradient with two rounded corners.
    List.AddRect(
        core::UiRectDrawOptions{
            .Rect =
                {.Min = {16.0f, 112.0f},
                 .Size = {208.0f, 48.0f},
                 .CornerRadii = core::Vec4{0.0f, 24.0f, 0.0f, 24.0f},
                 .GradientDirection = {1.0f, 0.0f},
                 .GradientEndColorRgba8 = Yellow},
            .FillColorRgba8 = Green,
        }
    );
    // Clipped to its upper half.
    List.AddRect(
        core::UiRectDrawOptions{
            .Rect = {.Min = {240.0f, 16.0f}, .Size = {64.0f, 200.0f}},
            .FillColorRgba8 = Magenta,
            .Scissor = core::UiScissor{.X = 240, .Y = 16, .Width = 64u, .Height = 100u},
        }
    );
    return List;
}

std::array<u8, 4> PixelAt(const render::ImageRgba8& Image, u32 X, u32 Y) {
    const usize Offset = (static_cast<usize>(Y) * Image.Width + X) * 4ULL;
    return {Image.Pixels[Offset], Image.Pixels[Offset + 1], Image.Pixels[Offset + 2], Image.Pixels[Offset + 3]};
}

bool IsNear(const std::array<u8, 4>& Pixel, u32 Rgba8) {
    for (u32 Channel = 0; Channel < 3u; ++Channel) {
        const auto Expected = static_cast<i32>((Rgba8 >> (Channel * 8u)) & 0xFFu);
        if (std::abs(static_cast<i32>(Pixel[Channel]) - Expected) > 3) {
            return false;
        }
    }
    return true;
}

bool IsSame(const std::array<u8, 4>& Left, const std::array<u8, 4>& Right) {
    for (u32 Channel = 0; Channel < 3u; ++Channel) {
        if (std::abs(static_cast<i32>(Left[Channel]) - static_cast<i32>(Right[Channel])) > 3) {
            return false;
        }
    }
    return true;
}

}  // namespace

TEST_CASE("UI draw list Rect shapes: rounded corners, border, gradient, scissor", "[render][ui][golden]") {
    const test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(test::MakeGpuSceneConfig("plana-ui-draw-list", "", Width, Height))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping UI draw list shapes");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::ImageRgba8 Background{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Background, true));
    Engine.GetRenderer()->SetUiDrawList(render::UiDrawLayer::Tools, MakeShapes());
    render::ImageRgba8 Shapes{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Shapes, true));
    REQUIRE(Shapes.Width == Width);
    REQUIRE(Shapes.Height == Height);
    CHECK(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls == 4u);

    // Rounded rectangle: filled center, background in the cut corner.
    CHECK(IsNear(PixelAt(Shapes, 64, 48), Red));
    CHECK(IsSame(PixelAt(Shapes, 18, 18), PixelAt(Background, 18, 18)));
    // Border inside the edge, fill inside the border.
    CHECK(IsNear(PixelAt(Shapes, 131, 48), White));
    CHECK(IsNear(PixelAt(Shapes, 176, 48), Blue));
    // Gradient: start color on the left, end color on the right.
    CHECK(IsNear(PixelAt(Shapes, 17, 136), Green));
    CHECK(IsNear(PixelAt(Shapes, 222, 136), Yellow));
    CHECK(PixelAt(Shapes, 120, 136)[0] > PixelAt(Shapes, 17, 136)[0] + 60);
    // Scissor: drawn above the cut, background below.
    CHECK(IsNear(PixelAt(Shapes, 272, 60), Magenta));
    CHECK(IsSame(PixelAt(Shapes, 272, 180), PixelAt(Background, 272, 180)));

    // The draw list is used by one frame only.
    render::ImageRgba8 After{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(After, true));
    CHECK(IsSame(PixelAt(After, 64, 48), PixelAt(Background, 64, 48)));

    test::CheckGoldenImage(
        "ui_draw_list_shapes_320x240.png",
        Shapes,
        Engine.GetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer
    );

    Engine.Shutdown();
}
