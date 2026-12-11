#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Point / spot lights through clustered forward shading on the local_lights scene.

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::MakeGpuSceneConfig("plana-local-lights", PLANA_TEST_SCENE_DIR "/local_lights.scene.json");
}

// Mean BT.709 luma (0..1) of the pixel rectangle [X0, X1) x [Y0, Y1).
void SetLocalLightsEnabled(world::World& SimWorld, bool Enabled) {
    SimWorld.Each<world::PointLightComponent>([&](world::EntityId, world::PointLightComponent& Light) {
        Light.Enabled = Enabled;
    });
    SimWorld.Each<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Light) {
        Light.Enabled = Enabled;
    });
}

}  // namespace

TEST_CASE("Local lights: clustered point / spot lights light the scene", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping local light test");
    }
    // Fixed exposure, so the lit / unlit captures compare radiance instead of the auto-exposure response.
    Engine.GetRenderTuning().EditParams([](runtime::RenderTuningParams& Params) {
        Params.AutoExposureEnabled = false;
    });
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const render::RenderFrameStats& Stats = TargetRenderer->GetLastFrameStats();
    CHECK(Stats.LocalLights == 4u);
    CHECK(Stats.LightClustersNonEmpty > 0u);
    CHECK(Stats.MaxLightsPerCluster >= 2u);
    const core::Json LightJson = TargetRenderer->Inspect()["local_lights"];
    CHECK(LightJson["light_count"].AsU32().value_or(0) == 4u);
    CHECK(LightJson["toon_key_light_index"].AsI64().value_or(0) == -1);
    CHECK(LightJson["dropped_cluster_entries"].AsU32().value_or(0) == 0u);
    // Night-stage exposure the scene's lights were authored for (physical light units, ARCHITECTURE 3.3).
    CHECK(TargetRenderer->Inspect()["exposure"]["camera_ev100"].AsF32().value_or(0.0f) == Catch::Approx(5.0f));

    render::ImageRgba8 Lit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Lit, true));
    REQUIRE(Lit.Width == 320u);
    REQUIRE(Lit.Height == 240u);

    SetLocalLightsEnabled(Engine.GetWorld(), false);
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().LocalLights == 0u);
    CHECK(TargetRenderer->Inspect()["local_lights"]["light_count"].AsU32().value_or(0) == 0u);
    render::ImageRgba8 Unlit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unlit, true));

    // The floor under the top spot (lower middle of the frame) and the whole frame are brighter with the lights.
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

TEST_CASE("A spot light cookie tints the light it casts", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(
            plana::test::MakeGpuSceneConfig("plana-spot-cookie", PLANA_TEST_SCENE_DIR "/spot_shadow.scene.json")
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping spot cookie test");
    }
    Engine.GetRenderTuning().EditParams([](runtime::RenderTuningParams& Params) {
        Params.AutoExposureEnabled = false;
    });
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Plain{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Plain, true));

    const auto SetCookie = [&Engine](const std::string& Path) {
        Engine.GetWorld().Each<world::SpotLightComponent>([&Path](world::EntityId, world::SpotLightComponent& Light) {
            Light.CookieTexturePath = Path;
        });
    };
    SetCookie("engine://lights/cookies/window_blinds");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Blinds{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Blinds, true));
    (void)test::SaveTestImage("spot_cookie_before", Plain);
    (void)test::SaveTestImage("spot_cookie_after", Blinds);

    // The blinds cut the lit floor right of the box into bright slats and dark bars: among 8 x 8 pixel blocks the
    // plain light reaches, some keep most of their light and some lose most of it.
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

    // Without a cookie the light is as before.
    SetCookie({});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 Cleared{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Cleared, true));
    CHECK(
        plana::test::MeanLuma(Cleared, 160, 110, 312, 200) ==
        Catch::Approx(plana::test::MeanLuma(Plain, 160, 110, 312, 200)).margin(0.01)
    );

    CHECK(Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("An IES profile shapes the brightness of a spot light", "[render][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(
            plana::test::MakeGpuSceneConfig("plana-spot-ies", PLANA_TEST_SCENE_DIR "/spot_shadow.scene.json")
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping spot IES profile test");
    }
    Engine.GetRenderTuning().EditParams([](runtime::RenderTuningParams& Params) {
        Params.AutoExposureEnabled = false;
    });
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Plain{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Plain, true));

    const auto SetProfile = [&Engine](const std::string& Path) {
        Engine.GetWorld().Each<world::SpotLightComponent>([&Path](world::EntityId, world::SpotLightComponent& Light) {
            Light.IesProfilePath = Path;
        });
    };
    SetProfile("engine://lights/ies/halo_rings");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Rings{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Rings, true));
    (void)test::SaveTestImage("spot_ies_before", Plain);
    (void)test::SaveTestImage("spot_ies_after", Rings);

    // The ringed beam lays bright and dark rings on the lit floor right of the box (the dark rings keep about a third
    // of the light): among 8 x 8 pixel blocks the plain light reaches, some keep most of their light and some lose
    // most.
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

    // Without a profile the light is as before.
    SetProfile({});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 Cleared{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Cleared, true));
    CHECK(
        plana::test::MeanLuma(Cleared, 160, 110, 312, 200) ==
        Catch::Approx(plana::test::MeanLuma(Plain, 160, 110, 312, 200)).margin(0.01)
    );

    CHECK(Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}
