#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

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
    Scene.Environment.SunIntensity = 3.2f;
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

// A thin plate over both boxes, less than half a meter from the sampled surface along the light.
[[nodiscard]] render::RenderObject MakeNearPlate(render::RenderShadingModelOverride Shading, u64 CharacterEntityId) {
    render::RenderObject Plate = MakeWhiteBox({0.0f, 0.3f, -2.6f}, {2.4f, 0.02f, 0.5f}, Shading);
    if (CharacterEntityId != 0u) {
        Plate.CharacterEntityId = CharacterEntityId;
    }
    return Plate;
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
    CAPTURE(Validation.Messages);
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("Toon light: only other casters shadow a character", "[render][toon]") {
    using enum render::RenderShadingModelOverride;
    constexpr u64 Character = 7u;
    constexpr u64 OtherCharacter = 8u;
    const bool SpotKey = GENERATE(false, true);
    CAPTURE(SpotKey);

    const test::ScopedConsoleSilence ConsoleSilence;
    render::RendererConfig Config{};
    Config.Width = ViewWidth;
    Config.Height = ViewHeight;
    Config.EnableValidation = true;
    render::Renderer TargetRenderer;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character shadow test");
    }

    render::RenderScene Scene = MakeTwoBoxScene(false);
    Scene.Objects[0].CharacterEntityId = Character;
    if (SpotKey) {
        Scene.Environment.SunIntensity = 0.0f;
        render::RenderLocalLight Key{};
        Key.Type = render::RenderLocalLightType::Spot;
        Key.WorldPosition = core::WorldPosition64{0.0, 4.0, 1.1};
        Key.Direction = glm::normalize(core::Vec3{0.0f, -1.0f, -1.0f});
        Key.RangeM = 20.0f;
        Key.Intensity = 60.0f;
        Key.OuterConeRadians = 0.6f;
        Key.InnerConeRadians = 0.5f;
        Key.CastShadows = true;
        Key.ToonKeyLight = true;
        Scene.LocalLights.push_back(Key);
    }
    const BoxLumas Open = RenderBoxes(TargetRenderer, Scene);

    const auto WithPlate = [&](render::RenderShadingModelOverride Shading, u64 CharacterEntityId) {
        render::RenderScene Covered = Scene;
        Covered.Objects.push_back(MakeNearPlate(Shading, CharacterEntityId));
        return RenderBoxes(TargetRenderer, Covered);
    };
    const BoxLumas OwnLimb = WithPlate(Toon, Character);
    const BoxLumas OwnPbrPart = WithPlate(LitPbr, Character);
    const BoxLumas ThinWall = WithPlate(LitPbr, 0u);
    const BoxLumas OtherLimb = WithPlate(Toon, OtherCharacter);
    CAPTURE(Open.Toon, OwnLimb.Toon, OwnPbrPart.Toon, ThinWall.Toon, OtherLimb.Toon);
    CAPTURE(Open.Pbr, OwnLimb.Pbr, OwnPbrPart.Pbr, ThinWall.Pbr, OtherLimb.Pbr);

    CHECK(OwnLimb.Toon > Open.Toon * 0.95);
    CHECK(OwnPbrPart.Toon > Open.Toon * 0.95);
    CHECK(ThinWall.Toon < Open.Toon * 0.8);
    CHECK(OtherLimb.Toon < Open.Toon * 0.8);
    for (const BoxLumas& Covered : {OwnLimb, OwnPbrPart, ThinWall, OtherLimb}) {
        CHECK(Covered.Pbr < Open.Pbr * 0.8);
    }

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CAPTURE(Validation.Messages);
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    TargetRenderer.Shutdown();
}
