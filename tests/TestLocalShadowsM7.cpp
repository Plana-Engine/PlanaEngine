#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/LocalShadowAtlas.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// M7 W6: spot light shadow atlas (tile allocation on the CPU, shadowed spot on the m7_spot_shadow scene).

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
    Cfg.InstanceName = "plana-m7-spot-shadow";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "engine://scenes/m7_spot_shadow.scene.json";
    Cfg.Window.Width = 320;
    Cfg.Window.Height = 240;
    return Cfg;
}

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

}  // namespace

TEST_CASE("Local shadow atlas tiles follow priority and never overlap", "[render][lights][shadow][m7]") {
    CHECK(render::ChooseLocalShadowTileSize(3.0f, 2048u) == 512u);
    CHECK(render::ChooseLocalShadowTileSize(1.0f, 2048u) == 256u);
    CHECK(render::ChooseLocalShadowTileSize(0.1f, 2048u) == 128u);

    const std::vector<render::LocalShadowCandidate> Candidates = {
        {.LightIndex = 0, .Priority = 0.2f},
        {.LightIndex = 1, .Priority = 2.0f},
        {.LightIndex = 2, .Priority = 0.9f},
        {.LightIndex = 3, .Priority = 2.0f},
        {.LightIndex = 4, .Priority = 0.6f},
        {.LightIndex = 5, .Priority = 5.0f},
        {.LightIndex = 6, .Priority = 0.05f},
        {.LightIndex = 7, .Priority = 1.7f},
        {.LightIndex = 8, .Priority = 0.01f},
    };
    std::vector<render::LocalShadowTile> Tiles;
    render::AllocateLocalShadowTiles(Candidates, 8u, 2048u, Tiles);
    REQUIRE(Tiles.size() == 8u);
    // Highest priority first, ties keep input order; the lowest-priority light is left out.
    CHECK(Tiles[0].LightIndex == 5u);
    CHECK(Tiles[1].LightIndex == 1u);
    CHECK(Tiles[2].LightIndex == 3u);
    CHECK(Tiles[3].LightIndex == 7u);
    for (const render::LocalShadowTile& Tile : Tiles) {
        CHECK(Tile.LightIndex != 8u);
        CHECK(Tile.X + Tile.Size <= 2048u);
        CHECK(Tile.Y + Tile.Size <= 2048u);
        CHECK(Tile.X % Tile.Size == 0u);
        CHECK(Tile.Y % Tile.Size == 0u);
    }
    for (usize A = 0; A < Tiles.size(); ++A) {
        for (usize B = A + 1u; B < Tiles.size(); ++B) {
            const bool Apart = Tiles[A].X + Tiles[A].Size <= Tiles[B].X || Tiles[B].X + Tiles[B].Size <= Tiles[A].X ||
                Tiles[A].Y + Tiles[A].Size <= Tiles[B].Y || Tiles[B].Y + Tiles[B].Size <= Tiles[A].Y;
            INFO("tiles " << A << " and " << B);
            CHECK(Apart);
        }
    }

    render::AllocateLocalShadowTiles(Candidates, 0u, 2048u, Tiles);
    CHECK(Tiles.empty());
    render::AllocateLocalShadowTiles(Candidates, 2u, 1024u, Tiles);
    REQUIRE(Tiles.size() == 2u);
    CHECK(Tiles[0].Size == 256u);
}

TEST_CASE("M7 spot shadows: a shadowed spot darkens the floor behind an occluder", "[render][lights][shadow][m7]") {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 spot shadow test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);
    CHECK(Ren->GetLastFrameStats().LocalShadowTiles == 1u);
    const nlohmann::json LightJson = Ren->Inspect()["local_lights"];
    CHECK(LightJson["shadow_atlas_tiles"].get<u32>() == 1u);
    CHECK(LightJson["shadow_atlas_resolution"].get<u32>() == 2048u);
    REQUIRE(LightJson["shadow_tile_sizes"].size() == 1u);

    render::ImageRgba8 Shadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Shadowed, true));

    Engine.GetWorld().EachDeterministic<world::SpotLightComponent>([](world::EntityId,
                                                                      world::SpotLightComponent& Light) {
        Light.CastShadows = false;
    });
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(Ren->GetLastFrameStats().LocalShadowTiles == 0u);
    render::ImageRgba8 Unshadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unshadowed, true));

    // Floor on the far side of the box from the spot (x 0.3..1.8 m, z -0.4..0.4 m in the scene).
    const double InShadow = MeanLuma(Shadowed, 174, 130, 214, 137);
    const double Lit = MeanLuma(Unshadowed, 174, 130, 214, 137);
    INFO("shadow region luma shadowed=" << InShadow << " unshadowed=" << Lit);
    CHECK(InShadow < Lit * 0.7);
    // The lit floor in front of the box is not darkened by the shadow map (no acne / misplaced tiles).
    const double LitFront = MeanLuma(Shadowed, 120, 150, 200, 175);
    const double LitFrontRef = MeanLuma(Unshadowed, 120, 150, 200, 175);
    INFO("front floor luma shadowed=" << LitFront << " unshadowed=" << LitFrontRef);
    CHECK(LitFront > LitFrontRef * 0.85);

    const rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    CHECK(Val.ErrorCount == 0u);
    CHECK(Val.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("M7 spot shadow golden image", "[render][lights][shadow][golden][m7]") {
    const std::filesystem::path GoldenPath = GetGoldenDir() / "m7_spot_shadow_320x240.png";
    if (!std::filesystem::exists(GoldenPath)) {
        SKIP("Golden not captured yet (captured on the reference PC): " << GoldenPath.string());
    }
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 spot shadow golden");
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
