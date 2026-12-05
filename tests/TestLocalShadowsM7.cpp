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

// Local light shadow atlas: tile allocation on the CPU, a shadowed spot (m7_spot_shadow) and a shadowed point light
// (point_shadow).

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m7-spot-shadow";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/m7_spot_shadow.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;
    return Config;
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
    render::AllocateLocalShadowTiles(Candidates, 8u, 32u, 2048u, Tiles);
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

    render::AllocateLocalShadowTiles(Candidates, 0u, 32u, 2048u, Tiles);
    CHECK(Tiles.empty());
    render::AllocateLocalShadowTiles(Candidates, 2u, 32u, 1024u, Tiles);
    REQUIRE(Tiles.size() == 2u);
    CHECK(Tiles[0].Size == 256u);
}

TEST_CASE("Point lights get six cube face tiles at half the spot tile edge", "[render][lights][shadow]") {
    const render::LocalShadowCandidate Point{.LightIndex = 0, .Priority = 2.0f, .IsPoint = true};
    CHECK(render::ChooseLocalShadowCandidateTileSize(Point, 2048u) == 256u);
    // A low-priority point light stays at the minimum tile (a sixteenth of the atlas edge).
    CHECK(
        render::ChooseLocalShadowCandidateTileSize({.LightIndex = 0, .Priority = 0.1f, .IsPoint = true}, 2048u) == 128u
    );

    const std::vector<render::LocalShadowCandidate> Candidates = {
        {.LightIndex = 0, .Priority = 2.0f, .IsPoint = true},
        {.LightIndex = 1, .Priority = 2.0f, .IsPoint = false},
        {.LightIndex = 2, .Priority = 0.1f, .IsPoint = true},
    };
    std::vector<render::LocalShadowTile> Tiles;
    render::AllocateLocalShadowTiles(Candidates, 8u, 32u, 2048u, Tiles);
    // The spot's 512 tile comes first (larger tiles first), then each point light's six faces in order.
    REQUIRE(Tiles.size() == 13u);
    CHECK(Tiles[0].LightIndex == 1u);
    for (u32 Face = 0; Face < render::LocalShadowPointFaceCount; ++Face) {
        CHECK(Tiles[1u + Face].LightIndex == 0u);
        CHECK(Tiles[1u + Face].Face == Face);
        CHECK(Tiles[1u + Face].Size == 256u);
        CHECK(Tiles[7u + Face].LightIndex == 2u);
        CHECK(Tiles[7u + Face].Face == Face);
        CHECK(Tiles[7u + Face].Size == 128u);
    }
    for (usize A = 0; A < Tiles.size(); ++A) {
        for (usize B = A + 1u; B < Tiles.size(); ++B) {
            const bool Apart = Tiles[A].X + Tiles[A].Size <= Tiles[B].X || Tiles[B].X + Tiles[B].Size <= Tiles[A].X ||
                Tiles[A].Y + Tiles[A].Size <= Tiles[B].Y || Tiles[B].Y + Tiles[B].Size <= Tiles[A].Y;
            INFO("tiles " << A << " and " << B);
            CHECK(Apart);
        }
    }

    // A light gets all of its faces or none: with 10 tiles left after the spot, only the first point light fits.
    render::AllocateLocalShadowTiles(Candidates, 8u, 10u, 2048u, Tiles);
    REQUIRE(Tiles.size() == 7u);
    CHECK(Tiles[6].LightIndex == 0u);
    // MaxLights counts lights, not tiles.
    render::AllocateLocalShadowTiles(Candidates, 2u, 32u, 2048u, Tiles);
    CHECK(Tiles.size() == 7u);
}

TEST_CASE("Point light shadows darken the floor behind an occluder", "[render][lights][shadow]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config = MakeConfig();
    Config.InstanceName = "plana-point-shadow";
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/point_shadow.scene.json";
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping point light shadow test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == render::LocalShadowPointFaceCount);

    render::ImageRgba8 Shadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Shadowed, true));

    Engine.GetWorld().EachDeterministic<world::PointLightComponent>([](world::EntityId,
                                                                       world::PointLightComponent& Light) {
        Light.CastShadows = false;
    });
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 0u);
    render::ImageRgba8 Unshadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unshadowed, true));
    (void)test::SaveTestImage("point_shadow_before", Unshadowed);
    (void)test::SaveTestImage("point_shadow_after", Shadowed);

    // Same framing and occluder as m7_spot_shadow; the point light hangs left of the box, so the floor right of the
    // box falls in its shadow (one cube face), and the floor in front of it stays lit (another face).
    const double InShadow = MeanLuma(Shadowed, 174, 130, 214, 137);
    const double Lit = MeanLuma(Unshadowed, 174, 130, 214, 137);
    INFO("shadow region luma shadowed=" << InShadow << " unshadowed=" << Lit);
    CHECK(InShadow < Lit * 0.7);
    const double LitFront = MeanLuma(Shadowed, 120, 150, 200, 175);
    const double LitFrontRef = MeanLuma(Unshadowed, 120, 150, 200, 175);
    INFO("front floor luma shadowed=" << LitFront << " unshadowed=" << LitFrontRef);
    CHECK(LitFront > LitFrontRef * 0.85);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M7 spot shadows: a shadowed spot darkens the floor behind an occluder", "[render][lights][shadow][m7]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M7 spot shadow test");
    }
    Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 1u);
    const nlohmann::json LightJson = TargetRenderer->Inspect()["local_lights"];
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
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 0u);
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

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
