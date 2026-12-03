#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// M7 W5: point / spot lights through clustered forward shading on the m7_local_lights scene.

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] std::filesystem::path GetGoldenDir() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m7-local-lights";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "engine://scenes/m7_local_lights.scene.json";
    Cfg.Window.Width = 320;
    Cfg.Window.Height = 240;
    return Cfg;
}

// Mean Rec.709 luma (0..1) of the pixel rectangle [X0, X1) x [Y0, Y1).
[[nodiscard]] double MeanLuma(const render::ImageRgba8& Image, u32 X0, u32 Y0, u32 X1, u32 Y1) {
    double Sum = 0.0;
    u64 Count = 0;
    for (u32 Y = Y0; Y < Y1; ++Y) {
        for (u32 X = X0; X < X1; ++X) {
            const usize Index = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
            Sum += (0.2126 * Image.Pixels[Index]) + (0.7152 * Image.Pixels[Index + 1u]) +
                (0.0722 * Image.Pixels[Index + 2u]);
            ++Count;
        }
    }
    return (Count > 0u) ? (Sum / (255.0 * static_cast<double>(Count))) : 0.0;
}

void SetLocalLightsEnabled(world::World& SimWorld, bool Enabled) {
    SimWorld.EachDeterministic<world::PointLightComponent>([&](world::EntityId, world::PointLightComponent& Light) {
        Light.Enabled = Enabled;
    });
    SimWorld.EachDeterministic<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Light) {
        Light.Enabled = Enabled;
    });
}

}  // namespace

TEST_CASE("M7 local lights: clustered point / spot lights light the scene", "[render][lights][m7]") {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 local light test");
    }
    // Fixed exposure, so the lit / unlit captures compare radiance instead of the auto-exposure response.
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);
    const render::RenderFrameStats& Stats = Ren->GetLastFrameStats();
    CHECK(Stats.LocalLights == 4u);
    CHECK(Stats.LightClustersNonEmpty > 0u);
    CHECK(Stats.MaxLightsPerCluster >= 2u);
    const nlohmann::json LightJson = Ren->Inspect()["local_lights"];
    CHECK(LightJson["light_count"].get<u32>() == 4u);
    CHECK(LightJson["toon_key_light_index"].get<i64>() == -1);
    CHECK(LightJson["dropped_cluster_entries"].get<u32>() == 0u);
    // Night-stage exposure the scene's lights were authored for (physical light units, AGENTS.md rule 20).
    CHECK(Ren->Inspect()["exposure"]["camera_ev100"].get<f32>() == Catch::Approx(5.0f));

    render::ImageRgba8 Lit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Lit, true));
    REQUIRE(Lit.Width == 320u);
    REQUIRE(Lit.Height == 240u);

    SetLocalLightsEnabled(Engine.GetWorld(), false);
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(Ren->GetLastFrameStats().LocalLights == 0u);
    CHECK(Ren->Inspect()["local_lights"]["light_count"].get<u32>() == 0u);
    render::ImageRgba8 Unlit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unlit, true));

    // The floor under the top spot (lower middle of the frame) and the whole frame are brighter with the lights.
    const double LitFloor = MeanLuma(Lit, 120, 150, 200, 210);
    const double UnlitFloor = MeanLuma(Unlit, 120, 150, 200, 210);
    INFO("floor luma lit=" << LitFloor << " unlit=" << UnlitFloor);
    CHECK(LitFloor > UnlitFloor * 1.5 + 0.02);
    const double LitAll = MeanLuma(Lit, 0, 0, 320, 240);
    const double UnlitAll = MeanLuma(Unlit, 0, 0, 320, 240);
    INFO("frame luma lit=" << LitAll << " unlit=" << UnlitAll);
    CHECK(LitAll > UnlitAll);

    const rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    CHECK(Val.ErrorCount == 0u);
    CHECK(Val.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("M7 local lights golden image", "[render][lights][golden][m7]") {
    const std::filesystem::path GoldenPath = GetGoldenDir() / "m7_local_lights_320x240.png";
    if (!std::filesystem::exists(GoldenPath)) {
        SKIP("Golden not captured yet (captured on the reference PC): " << GoldenPath.string());
    }
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 local light golden");
    }
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    render::ImageRgba8 Expected{};
    REQUIRE(render::LoadPng(GoldenPath.string(), Expected));
    render::GoldenDiffThresholds Thresholds{};
    Thresholds.MaxRmse = 0.025;
    Thresholds.MinSsim = 0.975;
    const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
    INFO("Golden RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
    CHECK(Diff.Passed);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}
