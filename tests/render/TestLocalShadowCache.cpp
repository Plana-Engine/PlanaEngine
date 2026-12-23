// Local lights keep the shadows of the casters that stay still. After every change the picture has to be the one a
// renderer without kept shadows draws.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 SettleFrames = 20;
constexpr const char* Fence = "engine://test/fence";
constexpr const char* CutOut = "engine://test/cut_out";
constexpr const char* Solid = "engine://test/solid";

// Upright boards. The second level of detail has only every other board.
[[nodiscard]] asset::MeshAssetData MakeFence(f32 BoardWidthM) {
    asset::MeshAssetData Mesh{};
    std::vector<u32> Coarse;
    for (u32 Board = 0; Board < 6u; ++Board) {
        const f32 Left = static_cast<f32>(Board) * 0.3f - 0.9f;
        const auto First = static_cast<u32>(Mesh.Vertices.size());
        for (const f32 X : {Left, Left + BoardWidthM}) {
            for (const f32 Y : {0.0f, 1.0f}) {
                Mesh.Vertices.push_back(
                    asset::PbrStaticVertex{
                        .Position = {X, Y, 0.0f},
                        .Normal = {0.0f, 0.0f, 1.0f},
                        .Tangent = {1.0f, 0.0f, 0.0f, 1.0f},
                    }
                );
            }
        }
        for (const u32 Offset : {0u, 2u, 1u, 1u, 2u, 3u}) {
            Mesh.Indices.push_back(First + Offset);
            if (Board % 2u == 0u) {
                Coarse.push_back(First + Offset);
            }
        }
    }
    const auto FineCount = static_cast<u32>(Mesh.Indices.size());
    Mesh.Indices.insert(Mesh.Indices.end(), Coarse.begin(), Coarse.end());
    Mesh.Header.TotalVertexCount = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Header.TotalIndexCount = static_cast<u32>(Mesh.Indices.size());
    Mesh.Header.SubmeshCount = 1;
    Mesh.Header.BoundingSphere = {0.0f, 0.5f, 0.0f, 1.3f};
    asset::SubmeshBinaryDescription Submesh{};
    Submesh.VertexCount = Mesh.Header.TotalVertexCount;
    Submesh.BoundingSphere = Mesh.Header.BoundingSphere;
    Submesh.LodCount = 2;
    Submesh.Lods[0].IndexCount = FineCount;
    Submesh.Lods[1].FirstIndex = FineCount;
    Submesh.Lods[1].IndexCount = static_cast<u32>(Coarse.size());
    Mesh.Submeshes.push_back(Submesh);
    return Mesh;
}

[[nodiscard]] render::RenderObject MakeBox(core::Vec3 Center, core::Vec3 Size) {
    render::RenderObject Box{};
    Box.UseBindlessChecker = false;
    Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Box.Scale = Size;
    Box.TintColor = core::Vec4{0.8f, 0.8f, 0.8f, 1.0f};
    return Box;
}

enum StageObject : usize { Floor, Pillar, FenceObject, CutOutBox, ToonBox, ToonPlate };
enum StageLight : usize { Spot, Point };

struct ShadowStage {
    test::ScopedTemporaryDirectory Temporary{"plana_local_shadow_cache_test"};
    platform::VirtualFileSystem Files;
    core::JobSystem Jobs;
    asset::AssetManager Assets;
    render::Renderer TargetRenderer;
    asset::MeshLease FenceMesh;
    std::vector<asset::MaterialLease> Materials;
    render::RenderScene Scene;

    [[nodiscard]] bool Initialize() {
        REQUIRE(Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()}));
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        FenceMesh = Assets.RegisterMemoryMesh(Fence, MakeFence(0.15f));
        for (const auto& [Path, Alpha] : {std::pair{CutOut, 0.0f}, std::pair{Solid, 1.0f}}) {
            asset::MaterialAssetData Material{};
            Material.Description.AlphaMode = asset::MaterialAlphaMode::Mask;
            Material.Description.BaseColorFactor = {0.8f, 0.8f, 0.8f, Alpha};
            Materials.push_back(Assets.RegisterMemoryMaterial(Path, std::move(Material)));
        }
        render::RendererConfig Config{};
        Config.Width = 320;
        Config.Height = 240;
        Config.EnableValidation = true;
        Config.EnableSwapchain = false;
        Config.EnableReadback = true;
        Config.Files = &Files;
        Config.Assets = &Assets;
        return TargetRenderer.Initialize(Config).has_value();
    }

    void BuildScene() {
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 3.5, 5.0};
        Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.6f, -1.0f});
        Scene.Camera.AspectRatio = 320.0f / 240.0f;
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
        Scene.PostProcess.AutoExposureEnabled = false;
        Scene.Environment.SunIntensity = 0.0f;

        Scene.Objects.push_back(MakeBox({0.0f, -0.1f, 0.0f}, {12.0f, 0.2f, 12.0f}));
        Scene.Objects.push_back(MakeBox({-1.6f, 0.6f, 0.0f}, {0.4f, 1.2f, 0.4f}));
        render::RenderObject Boards = MakeBox({0.4f, 0.0f, -0.4f}, core::Vec3{1.0f});
        Boards.CookedMeshPath = Fence;
        Boards.WaitForAssetLoad = true;
        Boards.ForcedLodLevel = 0;
        Scene.Objects.push_back(Boards);
        render::RenderObject Holed = MakeBox({1.9f, 0.5f, 0.6f}, {0.5f, 1.0f, 0.5f});
        Holed.MaterialOverridePath = Solid;
        Holed.WaitForAssetLoad = true;
        Scene.Objects.push_back(Holed);
        render::RenderObject Toon = MakeBox({-0.6f, 0.4f, 1.2f}, {0.6f, 0.8f, 0.3f});
        Toon.ShadingOverride = render::RenderShadingModelOverride::Toon;
        Toon.CharacterEntityId = 7u;
        Scene.Objects.push_back(Toon);
        Toon.WorldPosition = core::WorldPosition64{-0.6, 1.1, 1.5};
        Toon.Scale = core::Vec3{0.9f, 0.04f, 0.5f};
        Scene.Objects.push_back(Toon);

        render::RenderLocalLight Light{};
        Light.Type = render::RenderLocalLightType::Spot;
        Light.WorldPosition = core::WorldPosition64{-2.5, 4.0, 2.5};
        Light.Direction = glm::normalize(core::Vec3{0.6f, -1.0f, -0.6f});
        Light.RangeM = 14.0f;
        Light.Intensity = 40.0f;
        Light.OuterConeRadians = 0.7f;
        Light.InnerConeRadians = 0.6f;
        Light.CastShadows = true;
        Light.ToonKeyLight = true;
        Scene.LocalLights.push_back(Light);
        Light.Type = render::RenderLocalLightType::Point;
        Light.WorldPosition = core::WorldPosition64{2.4, 1.8, -1.2};
        Light.RangeM = 9.0f;
        Light.Intensity = 6.0f;
        Light.ToonKeyLight = false;
        Scene.LocalLights.push_back(Light);
    }

    [[nodiscard]] render::ImageRgba8 Draw(u32 FrameCount = 1) {
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
        return Image;
    }

    // An atlas of another size starts empty.
    [[nodiscard]] render::ImageRgba8 DrawWithoutKeptShadows() {
        const u32 Resolution = std::exchange(Scene.LocalLightSettings.ShadowAtlasResolution, 512u);
        (void)Draw();
        Scene.LocalLightSettings.ShadowAtlasResolution = Resolution;
        render::ImageRgba8 Image = Draw();
        CHECK(GetStats().LocalShadowStillTilesDrawn == GetStats().LocalShadowTiles);
        return Image;
    }

    [[nodiscard]] const render::RenderFrameStats& GetStats() const {
        return TargetRenderer.GetLastFrameStats();
    }
};

[[nodiscard]] f64 DifferentShare(const render::ImageRgba8& A, const render::ImageRgba8& B) {
    REQUIRE(A.Pixels.size() == B.Pixels.size());
    usize Different = 0;
    for (usize Pixel = 0; Pixel < A.Pixels.size(); Pixel += 4u) {
        i32 Largest = 0;
        for (usize Channel = 0; Channel < 3u; ++Channel) {
            Largest = std::max(Largest, std::abs(i32{A.Pixels[Pixel + Channel]} - i32{B.Pixels[Pixel + Channel]}));
        }
        Different += Largest > 2 ? 1u : 0u;
    }
    return static_cast<f64>(Different) / static_cast<f64>(A.Pixels.size() / 4u);
}

}  // namespace

TEST_CASE("Kept local shadows match freshly drawn ones after every change", "[render][lights][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping local shadow cache test");
    }
    Stage.BuildScene();
    render::RenderScene& Scene = Stage.Scene;

    struct Change {
        std::string Name;
        std::function<void()> Apply;
    };
    const auto Rotate = [](render::RenderObject& Object) {
        Object.Rotation = glm::angleAxis(0.7f, core::Axis::Up);
    };
    const std::vector<Change> Changes{
        {"a caster moves",
         [&] {
             Scene.Objects[Pillar].WorldPosition.X += 0.5;
         }},
        {"a caster turns",
         [&] {
             Rotate(Scene.Objects[FenceObject]);
         }},
        {"a caster grows",
         [&] {
             Scene.Objects[Pillar].Scale.y = 2.0f;
         }},
        {"a caster changes its mesh detail",
         [&] {
             Scene.Objects[FenceObject].ForcedLodLevel = 1;
         }},
        {"a caster is cut out",
         [&] {
             Scene.Objects[CutOutBox].MaterialOverridePath = CutOut;
         }},
        {"a caster is solid again",
         [&] {
             Scene.Objects[CutOutBox].MaterialOverridePath = Solid;
         }},
        {"a tint cuts a caster out",
         [&] {
             Scene.Objects[CutOutBox].TintColor.a = 0.1f;
         }},
        {"a caster stops casting",
         [&] {
             Scene.Objects[FenceObject].CastShadows = false;
         }},
        {"a caster casts again",
         [&] {
             Scene.Objects[FenceObject].CastShadows = true;
         }},
        {"a caster belongs to another character",
         [&] {
             Scene.Objects[ToonPlate].CharacterEntityId = 8u;
         }},
        {"a caster spawns",
         [&] {
             Scene.Objects.push_back(MakeBox({0.9f, 0.5f, 1.4f}, {0.3f, 1.0f, 0.3f}));
         }},
        {"a caster despawns",
         [&] {
             Scene.Objects.pop_back();
         }},
        {"a light moves",
         [&] {
             Scene.LocalLights[Point].WorldPosition.X -= 0.8;
         }},
        // So little that the light still reaches the same casters.
        {"a light turns",
         [&] {
             Scene.LocalLights[Spot].Direction = glm::normalize(core::Vec3{0.57f, -1.0f, -0.57f});
         }},
        {"a light opens its cone",
         [&] {
             Scene.LocalLights[Spot].OuterConeRadians = 0.72f;
         }},
        {"a light goes out",
         [&] {
             Scene.LocalLights.pop_back();
         }},
        {"the camera moves", [&] {
             Scene.Camera.WorldOrigin = core::WorldPosition64{0.6, 3.1, 4.2};
             Scene.Camera.Forward = glm::normalize(core::Vec3{-0.1f, -0.6f, -1.0f});
         }},
    };

    // The same pixels, but for the few where the smallest rounding of the camera's position decides.
    constexpr f64 RoundingShare = 0.0005;
    render::ImageRgba8 Before = Stage.Draw(SettleFrames);
    REQUIRE(Stage.GetStats().LocalShadowTiles == 7u);
    for (const Change& Step : Changes) {
        INFO(Step.Name);
        (void)Stage.Draw(SettleFrames);
        CHECK(Stage.GetStats().LocalShadowTilesDrawn == 0u);
        Step.Apply();
        const render::ImageRgba8 AtOnce = Stage.Draw();
        const render::ImageRgba8 Settled = Stage.Draw(SettleFrames);
        CHECK(Stage.GetStats().LocalShadowTilesDrawn == 0u);
        const render::ImageRgba8 Fresh = Stage.DrawWithoutKeptShadows();
        CHECK(DifferentShare(AtOnce, Fresh) <= RoundingShare);
        CHECK(DifferentShare(Settled, Fresh) <= RoundingShare);
        CHECK(DifferentShare(Before, Fresh) > 0.001);
        Before = Fresh;
    }

    const rhi::ValidationStats Validation = Stage.TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    Stage.TargetRenderer.Shutdown();
}

TEST_CASE("A walking caster leaves no shadow behind and spares the others", "[render][lights][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping local shadow cache test");
    }
    Stage.BuildScene();
    render::RenderObject& Walker = Stage.Scene.Objects[Pillar];
    (void)Stage.Draw(SettleFrames);

    // The first step takes it out of the kept shadows. From then on it is drawn over them.
    Walker.WorldPosition.X += 0.05;
    (void)Stage.Draw();
    CHECK(Stage.GetStats().LocalShadowStillTilesDrawn > 0u);
    render::ImageRgba8 Walking{};
    for (u32 Step = 0; Step < 30u; ++Step) {
        Walker.WorldPosition.X += 0.05;
        Walking = Stage.Draw();
        CHECK(Stage.GetStats().LocalShadowStillTilesDrawn == 0u);
        CHECK(Stage.GetStats().LocalShadowTilesDrawn > 0u);
    }
    CHECK(DifferentShare(Walking, Stage.DrawWithoutKeptShadows()) == 0.0);

    // Gone in the middle of a step.
    Walker.WorldPosition.X += 0.05;
    (void)Stage.Draw();
    Walker.CastShadows = false;
    const render::ImageRgba8 Gone = Stage.Draw();
    CHECK(DifferentShare(Walking, Gone) > 0.001);
    CHECK(DifferentShare(Gone, Stage.DrawWithoutKeptShadows()) == 0.0);

    // Another mesh of the same size takes the memory of the old one, without a frame in between.
    render::GpuAssetCache& GpuAssets = Stage.TargetRenderer.GetGpuAssetCache();
    GpuAssets.MarkAllUnused();
    REQUIRE(GpuAssets.ReleaseUnused({}) > 0u);
    Stage.TargetRenderer.GetDevice().WaitIdle();
    Stage.FenceMesh = Stage.Assets.RegisterMemoryMesh(Fence, MakeFence(0.28f));
    const render::ImageRgba8 WiderBoards = Stage.Draw(SettleFrames);
    CHECK(DifferentShare(Gone, WiderBoards) > 0.001);
    CHECK(DifferentShare(WiderBoards, Stage.DrawWithoutKeptShadows()) == 0.0);
    Stage.TargetRenderer.Shutdown();
}
