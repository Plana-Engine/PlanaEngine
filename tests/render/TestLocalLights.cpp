#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/EngineTuningStore.h"
#include "plana/world/World.h"

// Point / spot lights through clustered forward shading on the local_lights scene.

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::MakeGpuSceneConfig("plana-local-lights", PLANA_TEST_SCENE_DIR "/local_lights.scene.json");
}

// Mean BT.709 luma (0..1) of the pixel rectangle [X0, X1) x [Y0, Y1).
void SetLocalLightsEnabled(world::World& SimWorld, bool Enabled) {
    SimWorld.EachDeterministic<world::PointLightComponent>([&](world::EntityId, world::PointLightComponent& Light) {
        Light.Enabled = Enabled;
    });
    SimWorld.EachDeterministic<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Light) {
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
    Engine.GetEngineTuning().EditEngineParams([](world::EngineTuningParams& Params) {
        Params.AutoExposureEnabled = false;
    });
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const render::RenderFrameStats& Stats = TargetRenderer->GetLastFrameStats();
    CHECK(Stats.LocalLights == 4u);
    CHECK(Stats.LightClustersNonEmpty > 0u);
    CHECK(Stats.MaxLightsPerCluster >= 2u);
    const nlohmann::json LightJson = TargetRenderer->Inspect()["local_lights"];
    CHECK(LightJson["light_count"].get<u32>() == 4u);
    CHECK(LightJson["toon_key_light_index"].get<i64>() == -1);
    CHECK(LightJson["dropped_cluster_entries"].get<u32>() == 0u);
    // Night-stage exposure the scene's lights were authored for (physical light units, ARCHITECTURE 3.3).
    CHECK(TargetRenderer->Inspect()["exposure"]["camera_ev100"].get<f32>() == Catch::Approx(5.0f));

    render::ImageRgba8 Lit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Lit, true));
    REQUIRE(Lit.Width == 320u);
    REQUIRE(Lit.Height == 240u);

    SetLocalLightsEnabled(Engine.GetWorld(), false);
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().LocalLights == 0u);
    CHECK(TargetRenderer->Inspect()["local_lights"]["light_count"].get<u32>() == 0u);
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
