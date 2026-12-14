#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/LocalShadowAtlas.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Local light shadow atlas: tile allocation on the CPU, a shadowed spot (spot_shadow) and a shadowed point light
// (point_shadow).

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::MakeGpuSceneConfig("plana-spot-shadow", PLANA_TEST_SCENE_DIR "/spot_shadow.scene.json");
}

}  // namespace

TEST_CASE("Local shadow atlas tiles follow priority and never overlap", "[render][lights][shadow]") {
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
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = MakeConfig();
    Config.InstanceName = "plana-point-shadow";
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/point_shadow.scene.json";
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping point light shadow test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == render::LocalShadowPointFaceCount);

    render::ImageRgba8 Shadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Shadowed, true));

    Engine.GetWorld().Each<world::PointLightComponent>([](world::EntityId, world::PointLightComponent& Light) {
        Light.CastShadows = false;
    });
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 0u);
    render::ImageRgba8 Unshadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unshadowed, true));
    (void)test::SaveTestImage("point_shadow_before", Unshadowed);
    (void)test::SaveTestImage("point_shadow_after", Shadowed);

    // Same framing and occluder as spot_shadow; the point light hangs left of the box, so the floor right of the
    // box falls in its shadow (one cube face), and the floor in front of it stays lit (another face).
    const double InShadow = plana::test::MeanLuma(Shadowed, 174, 130, 214, 137);
    const double Lit = plana::test::MeanLuma(Unshadowed, 174, 130, 214, 137);
    INFO("shadow region luma shadowed=" << InShadow << " unshadowed=" << Lit);
    CHECK(InShadow < Lit * 0.7);
    const double LitFront = plana::test::MeanLuma(Shadowed, 120, 150, 200, 175);
    const double LitFrontRef = plana::test::MeanLuma(Unshadowed, 120, 150, 200, 175);
    INFO("front floor luma shadowed=" << LitFront << " unshadowed=" << LitFrontRef);
    CHECK(LitFront > LitFrontRef * 0.85);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("Point light shadows keep a wall that reaches past the light", "[render][lights][shadow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = MakeConfig();
    Config.InstanceName = "plana-point-shadow-wall";
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/point_shadow.scene.json";
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping point light wall shadow test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));

    // The box becomes a wall taller than the light, just left of it: the downward cube face sees the wall's
    // triangles cross the light's own height, and they must still block the floor behind the wall.
    world::World& SimWorld = Engine.GetWorld();
    const world::EntityId Wall = SimWorld.FindEntityByName("Occluder");
    const world::EntityId Light = SimWorld.FindEntityByName("ShadowPoint");
    REQUIRE(Wall.IsValid());
    REQUIRE(Light.IsValid());
    auto* WallTransform = SimWorld.TryGet<world::TransformComponent>(Wall);
    REQUIRE(WallTransform != nullptr);
    WallTransform->Position = core::WorldPosition64{1.4, 2.0, 0.0};
    WallTransform->Scale = core::Vec3{0.1f, 4.0f, 8.0f};
    auto* LightTransform = SimWorld.TryGet<world::TransformComponent>(Light);
    REQUIRE(LightTransform != nullptr);
    LightTransform->Position = core::WorldPosition64{1.8, 2.2, 0.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    render::ImageRgba8 Shadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Shadowed, true));
    SimWorld.Each<world::PointLightComponent>([](world::EntityId, world::PointLightComponent& PointLight) {
        PointLight.CastShadows = false;
    });
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    render::ImageRgba8 Unshadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unshadowed, true));
    (void)test::SaveTestImage("point_shadow_wall_before", Unshadowed);
    (void)test::SaveTestImage("point_shadow_wall_after", Shadowed);

    // The floor just behind the wall (screen right of its foot), lit through the wall when the downward face lost it.
    constexpr u32 BehindX0 = 120;
    constexpr u32 BehindY0 = 130;
    constexpr u32 BehindX1 = 165;
    constexpr u32 BehindY1 = 200;
    const double Behind = plana::test::MeanLuma(Shadowed, BehindX0, BehindY0, BehindX1, BehindY1);
    const double Reference = plana::test::MeanLuma(Unshadowed, BehindX0, BehindY0, BehindX1, BehindY1);
    INFO("floor behind the wall luma shadowed=" << Behind << " unshadowed=" << Reference);
    CHECK(Behind < Reference * 0.5);
    CHECK(TargetRenderer->GetDevice().GetValidationStats().ErrorCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("The render quality tier sets the shadow map sizes and budget", "[render][lights][shadow][runtime]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping render quality tier test");
    }
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const auto AtlasResolution = [TargetRenderer]() {
        return TargetRenderer->Inspect()["local_lights"]["shadow_atlas_resolution"].AsU32().value_or(0);
    };
    const auto SunResolution = [TargetRenderer]() {
        return TargetRenderer->Inspect()["shadow_map_resolution"].AsU32().value_or(0);
    };

    // render.json keeps a 2048 atlas and 2048 sun cascades; the atlas and sun sizes follow the render tuning.
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(AtlasResolution() == 2048u);
    CHECK(SunResolution() == 2048u);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 1u);
    REQUIRE(Engine.PatchTuning(
        "render",
        core::Json{
            {"local_shadow_atlas_resolution", 1024},
            {"sun_shadow_map_resolution", 1024},
            {"local_shadow_max_lights", 2}
        }
    ));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(AtlasResolution() == 1024u);
    CHECK(SunResolution() == 1024u);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 1u);
    REQUIRE(Engine.PatchTuning("render", core::Json{{"sun_shadow_map_resolution", 4096}}));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(SunResolution() == 4096u);

    // No shadowed local lights draws no tile.
    REQUIRE(Engine.PatchTuning("render", core::Json{{"local_shadow_max_lights", 0}}));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 0u);
    CHECK(TargetRenderer->GetDevice().GetValidationStats().ErrorCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("Spot shadows: a shadowed spot darkens the floor behind an occluder", "[render][lights][shadow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping spot shadow test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 1u);
    const core::Json LightJson = TargetRenderer->Inspect()["local_lights"];
    CHECK(LightJson["shadow_atlas_tiles"].AsU32().value_or(0) == 1u);
    CHECK(LightJson["shadow_atlas_resolution"].AsU32().value_or(0) == 2048u);
    REQUIRE(LightJson["shadow_tile_sizes"].Size() == 1u);

    render::ImageRgba8 Shadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Shadowed, true));

    Engine.GetWorld().Each<world::SpotLightComponent>([](world::EntityId, world::SpotLightComponent& Light) {
        Light.CastShadows = false;
    });
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().LocalShadowTiles == 0u);
    render::ImageRgba8 Unshadowed{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Unshadowed, true));

    // Floor on the far side of the box from the spot (x 0.3..1.8 m, z -0.4..0.4 m in the scene).
    const double InShadow = plana::test::MeanLuma(Shadowed, 174, 130, 214, 137);
    const double Lit = plana::test::MeanLuma(Unshadowed, 174, 130, 214, 137);
    INFO("shadow region luma shadowed=" << InShadow << " unshadowed=" << Lit);
    CHECK(InShadow < Lit * 0.7);
    // The lit floor in front of the box is not darkened by the shadow map (no acne / misplaced tiles).
    const double LitFront = plana::test::MeanLuma(Shadowed, 120, 150, 200, 175);
    const double LitFrontRef = plana::test::MeanLuma(Unshadowed, 120, 150, 200, 175);
    INFO("front floor luma shadowed=" << LitFront << " unshadowed=" << LitFrontRef);
    CHECK(LitFront > LitFrontRef * 0.85);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}
