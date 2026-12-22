#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/EnumNames.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/RenderSettings.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 ViewWidth = 320u;
constexpr u32 ViewHeight = 240u;

[[nodiscard]] render::RenderObject MakeWhiteBox(
    core::Vec3 Center,
    core::Vec3 Size,
    render::RenderShadingModelOverride Shading
) {
    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Box.Scale = Size;
    Box.TintColor = core::Vec4{0.8f, 0.8f, 0.8f, 1.0f};
    Box.ShadingOverride = Shading;
    return Box;
}

// A toon box (left) and a PBR box (right) of the same color; the roof hides both from the sun.
[[nodiscard]] render::RenderScene MakeTwoBoxScene(bool WithRoof) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = static_cast<f32>(ViewWidth) / static_cast<f32>(ViewHeight);
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.SunDirection = glm::normalize(core::Vec3{0.0f, 1.0f, 1.0f});
    const core::Vec3 SkyColor{0.3f, 0.3f, 0.3f};
    Scene.Environment.SkyZenithColor = SkyColor;
    Scene.Environment.SkyHorizonColor = SkyColor;
    Scene.Environment.GroundColor = SkyColor;
    using enum render::RenderShadingModelOverride;
    Scene.Objects.push_back(MakeWhiteBox({-0.6f, 0.0f, -3.0f}, {0.8f, 0.8f, 0.2f}, Toon));
    Scene.Objects.push_back(MakeWhiteBox({0.6f, 0.0f, -3.0f}, {0.8f, 0.8f, 0.2f}, LitPbr));
    if (WithRoof) {
        Scene.Objects.push_back(MakeWhiteBox({0.0f, 3.0f, 0.0f}, {8.0f, 0.2f, 8.0f}, LitPbr));
    }
    return Scene;
}

struct BoxLumas {
    double Toon = 0.0;
    double Pbr = 0.0;
};

[[nodiscard]] BoxLumas RenderBoxes(render::Renderer& TargetRenderer, const render::RenderScene& Scene) {
    TargetRenderer.SetRenderScene(Scene);
    for (u32 Frame = 0; Frame < 8u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
    return BoxLumas{
        .Toon = test::MeanLuma(Image, 105u, 110u, 125u, 130u),
        .Pbr = test::MeanLuma(Image, 195u, 110u, 215u, 130u),
    };
}

}  // namespace

TEST_CASE("Toon light: a cast shadow removes the key light and the cap follows the exposure", "[render][toon]") {
    const test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = ViewWidth;
    Config.Height = ViewHeight;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping toon cast shadow test");
    }

    SECTION("in shade a toon surface is as bright as a PBR surface of its color") {
        const BoxLumas Sunlit = RenderBoxes(TargetRenderer, MakeTwoBoxScene(false));
        const BoxLumas Shaded = RenderBoxes(TargetRenderer, MakeTwoBoxScene(true));
        INFO("sunlit toon " << Sunlit.Toon << " pbr " << Sunlit.Pbr);
        INFO("shaded toon " << Shaded.Toon << " pbr " << Shaded.Pbr);
        CHECK(Shaded.Pbr > 0.05);
        CHECK(Shaded.Toon < Sunlit.Toon * 0.8);
        CHECK(Shaded.Toon == Catch::Approx(Shaded.Pbr).epsilon(0.1));
    }

    SECTION("a longer exposure does not lift a sunlit toon surface over the light cap") {
        render::RenderScene Scene = MakeTwoBoxScene(false);
        Scene.Environment.SunIntensity = 20.0f;
        const BoxLumas Normal = RenderBoxes(TargetRenderer, Scene);
        Scene.PostProcess.ExposureCompensationEv = 1.5f;
        const BoxLumas Brighter = RenderBoxes(TargetRenderer, Scene);
        INFO("toon " << Normal.Toon << " -> " << Brighter.Toon);
        CHECK(Normal.Toon > 0.5);
        CHECK(Brighter.Toon == Catch::Approx(Normal.Toon).epsilon(0.02));
    }

    SECTION("the light cap shows a white toon surface just below the display limit with every tone mapper") {
        render::RenderScene Scene = MakeTwoBoxScene(false);
        Scene.Environment.SunIntensity = 2000.0f;
        Scene.SunDirection = glm::normalize(core::Vec3{0.0f, 0.2f, 1.0f});
        Scene.Environment.SunColor = core::Vec3{1.0f, 1.0f, 1.0f};
        Scene.Objects.front().TintColor = core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
        Scene.Toon.Shading.SpecularStrength = 0.0f;
        Scene.Toon.Shading.RimStrength = 0.0f;
        for (const render::ToneMapOperator ToneMapper : core::EnumValues<render::ToneMapOperator>) {
            Scene.PostProcess.ToneMapper = ToneMapper;
            const BoxLumas Capped = RenderBoxes(TargetRenderer, Scene);
            INFO(core::EnumName(ToneMapper) << " toon " << Capped.Toon * 255.0 << " pbr " << Capped.Pbr * 255.0);
            CHECK(Capped.Toon * 255.0 > 249.0);
            CHECK(Capped.Toon * 255.0 < 254.6);
        }
    }

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}
