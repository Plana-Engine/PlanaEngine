#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::InTestGame(
        plana::test::MakeGpuSceneConfig("plana-local-lights", "game://scenes/local_lights.scene.json")
    );
}

void ShowLocalLights(world::World& SimWorld, world::Visibility Shown) {
    std::vector<world::EntityId> Lights;
    SimWorld.Each<world::PointLightComponent>([&](world::EntityId Entity, const world::PointLightComponent&) {
        Lights.push_back(Entity);
    });
    SimWorld.Each<world::SpotLightComponent>([&](world::EntityId Entity, const world::SpotLightComponent&) {
        Lights.push_back(Entity);
    });
    for (const world::EntityId Light : Lights) {
        SimWorld.AddOrReplace<world::VisibilityComponent>(Light, world::VisibilityComponent{.Value = Shown});
    }
}

}  // namespace

TEST_CASE("Local lights: clustered point / spot lights light the scene", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping local light test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const render::RenderFrameStats& Stats = TargetRenderer->GetLastFrameStats();
    CHECK(Stats.LocalLights == 4u);
    CHECK(Stats.LightClustersNonEmpty > 0u);
    CHECK(Stats.MaxLightsPerCluster >= 2u);
    const core::Json LightJson = TargetRenderer->Inspect()["local_lights"];
    CHECK(LightJson["light_count"] == 4u);
    CHECK(LightJson["toon_key_light_index"] == -1);
    CHECK(LightJson["dropped_cluster_entries"] == 0u);
    CHECK(test::ValueOf(TargetRenderer->Inspect()["exposure"]["camera_ev100"].AsF32()) == Catch::Approx(5.0f));

    render::ImageRgba8 Lit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Lit, true));
    REQUIRE(Lit.Width == 320u);
    REQUIRE(Lit.Height == 240u);

    ShowLocalLights(Engine.GetWorld(), world::Visibility::Hidden);
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().LocalLights == 0u);
    CHECK(TargetRenderer->Inspect()["local_lights"]["light_count"] == 0u);
    render::ImageRgba8 Unlit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unlit, true));

    const double LitFloor = plana::test::MeanLuma(Lit, 120, 150, 200, 210);
    const double UnlitFloor = plana::test::MeanLuma(Unlit, 120, 150, 200, 210);
    INFO("floor luma lit=" << LitFloor << " unlit=" << UnlitFloor);
    CHECK(LitFloor > UnlitFloor * 1.5 + 0.02);
    const double LitAll = plana::test::MeanLuma(Lit, 0, 0, 320, 240);
    const double UnlitAll = plana::test::MeanLuma(Unlit, 0, 0, 320, 240);
    INFO("frame luma lit=" << LitAll << " unlit=" << UnlitAll);
    CHECK(LitAll > UnlitAll);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("Local lights: a scene with 100+ lights submits them all", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping many local lights test");
    }
    world::World& SimWorld = Engine.GetWorld();
    for (u32 Index = 0; Index < 100u; ++Index) {
        const world::EntityId Entity = SimWorld.Spawn("GridLight");
        const u32 Column = Index % 10u;
        const u32 Row = Index / 10u;
        world::TransformComponent Transform{};
        Transform.Position = core::WorldPosition64{static_cast<f64>(Column) - 4.5, 1.0, static_cast<f64>(Row) - 4.5};
        SimWorld.AddOrReplace<world::TransformComponent>(Entity, Transform);
        SimWorld.AddOrReplace<world::PointLightComponent>(Entity);
    }
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK(TargetRenderer->GetLastFrameStats().LocalLights == 104u);
    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("A spot light cookie tints the light it casts", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(
            plana::test::InTestGame(
                plana::test::MakeGpuSceneConfig("plana-spot-cookie", "game://scenes/spot_shadow.scene.json")
            )
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping spot cookie test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}, {"tone_mapper", "Neutral"}}));
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Plain{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Plain, true));

    const auto SetCookie = [&Engine](const std::string& Path) {
        Engine.GetWorld().Each<world::SpotLightComponent>([&Path](world::EntityId, world::SpotLightComponent& Light) {
            Light.CookieTexturePath = core::TexturePath(core::PathText{Path});
        });
    };
    SetCookie("engine://lights/cookies/window_blinds.png");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Blinds{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Blinds, true));
    test::SaveTestImage("spot_cookie_before", Plain);
    test::SaveTestImage("spot_cookie_after", Blinds);

    u32 DarkBlocks = 0;
    u32 BrightBlocks = 0;
    for (u32 Y = 110; Y + 8u <= 200u; Y += 8u) {
        for (u32 X = 160; X + 8u <= 312u; X += 8u) {
            const double Before = plana::test::MeanLuma(Plain, X, Y, X + 8u, Y + 8u);
            if (Before < 0.08) {
                continue;
            }
            const double Ratio = plana::test::MeanLuma(Blinds, X, Y, X + 8u, Y + 8u) / Before;
            DarkBlocks += Ratio < 0.4 ? 1u : 0u;
            BrightBlocks += Ratio > 0.7 ? 1u : 0u;
        }
    }
    INFO("blocks under the blinds: dark " << DarkBlocks << ", bright " << BrightBlocks);
    CHECK(DarkBlocks >= 4u);
    CHECK(BrightBlocks >= 4u);

    SetCookie({});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 Cleared{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Cleared, true));
    CHECK(
        plana::test::MeanLuma(Cleared, 160, 110, 312, 200) ==
        Catch::Approx(plana::test::MeanLuma(Plain, 160, 110, 312, 200)).margin(0.01)
    );

    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("An IES profile shapes the brightness of a spot light", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(
            plana::test::InTestGame(
                plana::test::MakeGpuSceneConfig("plana-spot-ies", "game://scenes/spot_shadow.scene.json")
            )
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping spot IES profile test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}, {"tone_mapper", "Neutral"}}));
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Plain{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Plain, true));

    const auto SetProfile = [&Engine](const std::string& Path) {
        Engine.GetWorld().Each<world::SpotLightComponent>([&Path](world::EntityId, world::SpotLightComponent& Light) {
            Light.IesProfilePath = core::LightProfilePath(core::PathText{Path});
        });
    };
    SetProfile("engine://lights/ies/halo_rings.ies");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Rings{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Rings, true));
    test::SaveTestImage("spot_ies_before", Plain);
    test::SaveTestImage("spot_ies_after", Rings);

    u32 DarkBlocks = 0;
    u32 BrightBlocks = 0;
    for (u32 Y = 110; Y + 8u <= 200u; Y += 8u) {
        for (u32 X = 160; X + 8u <= 312u; X += 8u) {
            const double Before = plana::test::MeanLuma(Plain, X, Y, X + 8u, Y + 8u);
            if (Before < 0.08) {
                continue;
            }
            const double Ratio = plana::test::MeanLuma(Rings, X, Y, X + 8u, Y + 8u) / Before;
            DarkBlocks += Ratio < 0.5 ? 1u : 0u;
            BrightBlocks += Ratio > 0.8 ? 1u : 0u;
        }
    }
    INFO("blocks under the rings: dark " << DarkBlocks << ", bright " << BrightBlocks);
    CHECK(DarkBlocks >= 4u);
    CHECK(BrightBlocks >= 4u);

    SetProfile({});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 Cleared{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Cleared, true));
    CHECK(
        plana::test::MeanLuma(Cleared, 160, 110, 312, 200) ==
        Catch::Approx(plana::test::MeanLuma(Plain, 160, 110, 312, 200)).margin(0.01)
    );

    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("Local lights: LightFlicker moves what is drawn, not the light's values", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping light flicker test");
    }
    world::World& SimWorld = Engine.GetWorld();
    const world::EntityId Fire = SimWorld.Spawn("Fire");
    SimWorld.AddOrReplace<world::TransformComponent>(Fire);
    SimWorld.AddOrReplace<world::PointLightComponent>(Fire, world::PointLightComponent{.IntensityLm = 500.0f});
    const auto DrawnFire = [&]() {
        const render::RenderScene Scene = Engine.BuildWorldRenderScene({});
        const auto Found = std::ranges::find(Scene.LocalLights, Fire.Pack64(), &render::RenderLocalLight::EntityId);
        REQUIRE(Found != Scene.LocalLights.end());
        return *Found;
    };
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const f32 Steady = DrawnFire().Intensity;

    constexpr f32 SwingRatio = 0.4f;
    constexpr f32 SwayM = 0.05f;
    SimWorld.AddOrReplace<world::LightFlickerComponent>(
        Fire,
        world::LightFlickerComponent{.BrightnessSwingRatio = SwingRatio, .SpeedHz = 5.0f, .SwayM = SwayM}
    );
    f32 Dimmest = Steady;
    f32 Brightest = Steady;
    f64 Farthest = 0.0;
    for (u32 Tick = 0; Tick < 60u; ++Tick) {
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        const render::RenderLocalLight Light = DrawnFire();
        Dimmest = std::min(Dimmest, Light.Intensity);
        Brightest = std::max(Brightest, Light.Intensity);
        Farthest = std::max(Farthest, glm::length(Light.WorldPosition.ToDVec3()));
    }
    CHECK(Dimmest < Steady * 0.95f);
    CHECK(Dimmest >= Steady * (1.0f - SwingRatio) * 0.999f);
    CHECK(Brightest > Steady * 1.05f);
    CHECK(Brightest <= Steady * (1.0f + SwingRatio) * 1.001f);
    CHECK(Farthest > 0.001);
    CHECK(Farthest <= static_cast<f64>(SwayM) * 1.8);
    CHECK(SimWorld.Get<world::PointLightComponent>(Fire).IntensityLm == 500.0f);
    CHECK(DrawnFire().Intensity == DrawnFire().Intensity);

    Engine.Shutdown();
}

TEST_CASE("An IES profile is as bright on the axis of the light as beside it", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(
            plana::test::InTestGame(
                plana::test::MakeGpuSceneConfig("plana-ies-axis", "game://scenes/spot_shadow.scene.json", 160, 120)
            )
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping IES axis test");
    }
    render::Renderer& TargetRenderer = *Engine.TryGetRenderer();

    // The camera sits in the light and looks along its axis at a wall.
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Axis::Forward;
    Scene.Camera.AspectRatio = 160.0f / 120.0f;
    Scene.Camera.FovYRadians = glm::radians(8.0f);
    Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.SkyIntensity = 0.0f;
    render::RenderObject Wall{};
    Wall.MeshKind = render::RenderMeshKind::Box;
    Wall.UseBindlessChecker = false;
    Wall.WorldPosition = core::WorldPosition64{0.0, 0.0, -5.5};
    Wall.Scale = core::Vec3{20.0f, 20.0f, 1.0f};
    Wall.TintColor = core::Vec4{0.8f, 0.8f, 0.8f, 1.0f};
    Scene.Objects.push_back(Wall);
    render::RenderLocalLight Light{};
    Light.Type = render::RenderLocalLightType::Spot;
    Light.WorldPosition = core::WorldPosition64{0.0, 0.0, 0.0};
    Light.Intensity = 40.0f;
    Light.RangeM = 20.0f;
    Light.InnerConeRadians = 0.7f;
    Light.OuterConeRadians = 0.8f;
    Light.IesProfilePath = "engine://lights/ies/halo_rings.ies";
    Scene.LocalLights.push_back(Light);
    TargetRenderer.SetRenderScene(std::move(Scene));
    for (u32 Frame = 0; Frame < 4u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    test::SaveTestImage("spot_ies_axis", Image);
    const double OnAxis = plana::test::MeanLuma(Image, 79, 59, 81, 61);
    const double TwoDegreesBeside = plana::test::MeanLuma(Image, 109, 59, 111, 61);
    INFO("on the axis " << OnAxis << ", two degrees beside it " << TwoDegreesBeside);
    REQUIRE(TwoDegreesBeside > 0.1);
    REQUIRE(TwoDegreesBeside < 0.95);
    CHECK(OnAxis > TwoDegreesBeside * 0.97);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}
