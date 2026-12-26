#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <vector>

#include "TerrainMesh.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTerrain.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 ViewSize = 256u;
constexpr const char* RedGround = "engine://test/red_ground";
constexpr const char* BlueGround = "engine://test/blue_ground";
constexpr const char* TerrainMaterial = "engine://test/terrain_material";
constexpr const char* TerrainWeights = "engine://test/terrain_weights";

[[nodiscard]] asset::MaterialAssetData MakeGround(f32 Red, f32 Blue) {
    asset::MaterialAssetData Ground{};
    Ground.Description.BaseColorFactor = {Red, 0.05f, Blue, 1.0f};
    return Ground;
}

struct TerrainStage {
    platform::VirtualFileSystem Files;
    core::JobSystem Jobs;
    asset::AssetManager Assets;
    render::Renderer TargetRenderer;

    [[nodiscard]] bool Initialize() {
        Files.Initialize(platform::VfsConfig{.CustomContentRoot = test::GetContentDirectory().string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        render::RendererConfig Config{};
        Config.Width = ViewSize;
        Config.Height = ViewSize;
        Config.EnableValidation = true;
        Config.EnableSwapchain = false;
        Config.EnableReadback = true;
        Config.Files = &Files;
        Config.Assets = &Assets;
        return TargetRenderer.Initialize(Config).has_value();
    }
};

// The mean of a channel over the half of the picture that lies west or east.
[[nodiscard]] f64 MeanOfHalf(const render::ImageRgba8& Image, bool East, u32 Channel) {
    f64 Sum = 0.0;
    for (u32 Y = 0; Y < Image.Height; ++Y) {
        for (u32 X = 0; X < Image.Width / 2u; ++X) {
            const u32 Column = East ? Image.Width - 1u - X : X;
            Sum += Image.Pixels[4u * (static_cast<usize>(Y) * Image.Width + Column) + Channel];
        }
    }
    return Sum / (0.5 * Image.Width * Image.Height);
}

}  // namespace

TEST_CASE("A terrain shows each ground material where its weight is, on every level", "[render][gpu][terrain]") {
    const test::ScopedConsoleSilence Quiet;
    TerrainStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("The renderer needs a Vulkan device");
    }
    const asset::TerrainAssetData Hills = test::MakeHills();
    const landscape::TerrainComponent Terrain{
        .Layers = {
            {.MaterialAssetPath = core::MaterialPath{RedGround}},
            {.MaterialAssetPath = core::MaterialPath{BlueGround}}
        },
    };
    const std::vector<asset::MaterialLease> Materials{
        Stage.Assets.RegisterMemoryMaterial(RedGround, MakeGround(0.8f, 0.05f)),
        Stage.Assets.RegisterMemoryMaterial(BlueGround, MakeGround(0.05f, 0.8f)),
        Stage.Assets
            .RegisterMemoryMaterial(TerrainMaterial, render_extract::MakeTerrainMaterial(Terrain, TerrainWeights)),
    };
    const asset::TextureLease Weights =
        Stage.Assets.RegisterMemoryTexture(TerrainWeights, render_extract::MakeTerrainWeightsTexture(Hills));

    // From straight above, with the first tile in view.
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 60.0, -32.0};
    Scene.Camera.Forward = core::Vec3{0.0f, -1.0f, 0.0f};
    Scene.Camera.Up = core::Axis::Forward;
    Scene.DirectionToSun = core::Axis::Up;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
    const asset::MeshLease Tile = Stage.Assets.RegisterMemoryMesh(
        "engine://test/tile",
        render_extract::MakeTerrainTile(Hills, {}, TerrainMaterial)
    );

    for (u32 Level = 0; Level < asset::MaxMeshLods; ++Level) {
        CAPTURE(Level);
        Scene.Objects.clear();
        render::RenderObject Ground{};
        Ground.CookedMeshPath = core::StringId::FromText("engine://test/tile");
        Ground.UseBindlessChecker = false;
        Ground.WaitForAssetLoad = true;
        Ground.ForcedLodLevel = static_cast<i32>(Level);
        Scene.Objects.push_back(Ground);
        for (u32 Frame = 0; Frame < 3u; ++Frame) {
            Stage.TargetRenderer.SetRenderScene(Scene);
            REQUIRE(Stage.TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(Stage.TargetRenderer.ReadLastFrameImage(Image));
        CHECK(MeanOfHalf(Image, false, 0u) > 1.5 * MeanOfHalf(Image, false, 2u));
        CHECK(MeanOfHalf(Image, true, 2u) > 1.5 * MeanOfHalf(Image, true, 0u));
    }
    CHECK(Stage.TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
}
