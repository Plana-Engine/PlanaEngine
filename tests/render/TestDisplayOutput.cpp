#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/EnumNames.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 Width = 128;
constexpr u32 Height = 256;

// Nothing but a dark sky that gets brighter toward the horizon.
[[nodiscard]] render::ImageRgba8 RenderDarkSky(
    render::Renderer& TargetRenderer,
    render::AntiAliasingMode AntiAliasing,
    f32 Contrast
) {
    render::RenderScene Scene{};
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.SkyZenithColor = core::Vec3{0.002f, 0.002f, 0.002f};
    Scene.Environment.SkyHorizonColor = core::Vec3{0.02f, 0.02f, 0.02f};
    Scene.Environment.GroundColor = core::Vec3{0.002f, 0.002f, 0.002f};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = static_cast<f32>(Width) / static_cast<f32>(Height);
    Scene.PostProcess.AntiAliasing = AntiAliasing;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.PostProcess.ColorGrading.Enabled = true;
    Scene.PostProcess.ColorGrading.Contrast = Contrast;
    TargetRenderer.SetRenderScene(Scene);
    REQUIRE(TargetRenderer.RenderFrame(true));
    REQUIRE(TargetRenderer.RenderFrame(true));
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    REQUIRE(Image.IsValid());
    return Image;
}

[[nodiscard]] std::vector<f64> MeanRedOfRows(const render::ImageRgba8& Image) {
    std::vector<f64> Rows(Height, 0.0);
    for (u32 Y = 0; Y < Height; ++Y) {
        for (u32 X = 0; X < Width; ++X) {
            Rows[Y] += static_cast<f64>(Image.Pixels[(static_cast<usize>(Y) * Width + X) * 4u]) / Width;
        }
    }
    return Rows;
}

}  // namespace

TEST_CASE("Dark gradients reach the screen without bands and without being cut to black", "[render][display]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = Width;
    Config.Height = Height;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the dark gradients");
    }

    constexpr std::array Modes{
        render::AntiAliasingMode::None,
        render::AntiAliasingMode::Fxaa,
        render::AntiAliasingMode::Taa,
    };
    for (const render::AntiAliasingMode Mode : Modes) {
        CAPTURE(core::EnumName(Mode));
        const std::vector<f64> Rows = MeanRedOfRows(RenderDarkSky(TargetRenderer, Mode, 1.0f));
        const auto [Darkest, Brightest] = std::ranges::minmax(Rows);
        CAPTURE(Darkest, Brightest);
        REQUIRE(Darkest > 3.0);
        REQUIRE(Brightest > Darkest + 10.0);
        REQUIRE(Brightest < 60.0);
        // In a band, every pixel of a row has the same value.
        const auto IsBand = [](f64 Mean) {
            return Mean == std::floor(Mean);
        };
        CHECK(std::ranges::count_if(Rows, IsBand) < static_cast<std::ptrdiff_t>(Height / 10));

        const std::vector<f64> MoreContrast = MeanRedOfRows(RenderDarkSky(TargetRenderer, Mode, 1.2f));
        for (u32 Y = 0; Y < Height; ++Y) {
            CAPTURE(Y, Rows[Y], MoreContrast[Y]);
            REQUIRE(MoreContrast[Y] > 0.2 * Rows[Y]);
            REQUIRE(MoreContrast[Y] < Rows[Y]);
        }
    }
    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
}
