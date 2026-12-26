#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 ViewWidth = 320u;
constexpr u32 ViewHeight = 240u;
constexpr const char* PlainMaterial = "engine://test/plain";
constexpr const char* PlantMaterial = "engine://test/plant";
constexpr const char* LeafMaterial = "engine://test/leaf";
constexpr const char* DarkMaterial = "engine://test/dark";

[[nodiscard]] render::RenderObject MakeBox(core::Vec3 Center, core::Vec3 Size, const char* Material = PlainMaterial) {
    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WaitForAssetLoad = true;
    Box.MaterialOverridePath = core::StringId::FromText(Material);
    Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Box.Scale = Size;
    return Box;
}

[[nodiscard]] std::shared_ptr<const render::RenderMeshCopies> MakeCopies(std::vector<render::RenderMeshCopy> Places) {
    auto Copies = std::make_shared<render::RenderMeshCopies>();
    Copies->Groups.push_back(
        {.First = 0, .Count = static_cast<u32>(Places.size()), .RadiusM = 10.0f, .MaxScale = 2.0f}
    );
    Copies->Copies = std::move(Places);
    return Copies;
}

// The camera looks north and a little down at a floor, with the sun behind it on the left.
[[nodiscard]] render::RenderScene MakeScene() {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 2.5, 6.0};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.35f, -1.0f});
    Scene.Camera.AspectRatio = static_cast<f32>(ViewWidth) / static_cast<f32>(ViewHeight);
    Scene.DirectionToSun = glm::normalize(core::Vec3{-0.6f, 1.0f, 0.4f});
    Scene.Environment.SunIntensity = 2.0f;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AmbientOcclusion.Enabled = false;
    Scene.Objects.push_back(MakeBox({0.0f, -0.05f, 0.0f}, {40.0f, 0.1f, 40.0f}));
    return Scene;
}

struct CopyStage {
    test::ScopedTemporaryDirectory Temporary{"plana_mesh_copies_test"};
    platform::VirtualFileSystem Files;
    core::JobSystem Jobs;
    asset::AssetManager Assets;
    render::Renderer TargetRenderer;
    std::vector<asset::MaterialLease> Materials;

    [[nodiscard]] bool Initialize() {
        Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        Materials.push_back(Assets.RegisterMemoryMaterial(PlainMaterial, asset::MaterialAssetData{}));
        asset::MaterialAssetData Plant{};
        Plant.Description.WindBend = 0.3f;
        Materials.push_back(Assets.RegisterMemoryMaterial(PlantMaterial, std::move(Plant)));
        asset::MaterialAssetData Leaf{};
        Leaf.Description.Translucency = 0.8f;
        Materials.push_back(Assets.RegisterMemoryMaterial(LeafMaterial, std::move(Leaf)));
        asset::MaterialAssetData Dark{};
        Dark.Description.BaseColorFactor = {0.05f, 0.05f, 0.05f, 1.0f};
        Materials.push_back(Assets.RegisterMemoryMaterial(DarkMaterial, std::move(Dark)));
        render::RendererConfig Config{};
        Config.Width = ViewWidth;
        Config.Height = ViewHeight;
        Config.EnableValidation = true;
        Config.EnableSwapchain = false;
        Config.EnableReadback = true;
        Config.Files = &Files;
        Config.Assets = &Assets;
        return TargetRenderer.Initialize(Config).has_value();
    }

    [[nodiscard]] render::ImageRgba8 Draw(const render::RenderScene& Scene, u32 Frames = 3u) {
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            TargetRenderer.SetRenderScene(Scene);
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    }
};

// The share of pixels that differ by more than a rounding step.
[[nodiscard]] f64 DifferingShare(const render::ImageRgba8& Left, const render::ImageRgba8& Right) {
    REQUIRE(Left.Pixels.size() == Right.Pixels.size());
    usize Differing = 0;
    for (usize Pixel = 0; Pixel < Left.Pixels.size(); Pixel += 4u) {
        const i32 Difference = std::abs(static_cast<i32>(Left.Pixels[Pixel]) - static_cast<i32>(Right.Pixels[Pixel]));
        Differing += Difference > 2 ? 1u : 0u;
    }
    return static_cast<f64>(Differing) / (static_cast<f64>(Left.Pixels.size()) / 4.0);
}

[[nodiscard]] i32 MiddleRed(const render::ImageRgba8& Image) {
    const usize Pixel = static_cast<usize>(ViewHeight / 2u) * ViewWidth + ViewWidth / 2u;
    return static_cast<i32>(Image.Pixels[Pixel * 4u]);
}

}  // namespace

TEST_CASE("Copies of a mesh look the same as objects of their own", "[render][gpu]") {
    const test::ScopedConsoleSilence Quiet;
    CopyStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("The renderer needs a Vulkan device");
    }
    const core::Quat EntityTurn = glm::angleAxis(0.5f, core::Axis::Up);
    const core::Vec3 EntityPosition{0.4f, 0.0f, 0.3f};
    const core::Mat4 InModel = glm::translate(core::Mat4{1.0f}, core::Vec3{0.2f, 0.8f, 0.0f}) *
        glm::scale(core::Mat4{1.0f}, core::Vec3{0.6f, 1.6f, 1.0f});
    const std::vector<render::RenderMeshCopy> Places{
        {.Position = {-1.8f, 0.0f, 0.0f}, .Scale = 1.0f, .VisibleDistanceM = 500.0f},
        {.Position = {0.0f, 0.0f, -1.0f},
         .Scale = 1.5f,
         .Rotation = glm::angleAxis(0.7f, glm::normalize(core::Vec3{0.3f, 1.0f, 0.2f})),
         .VisibleDistanceM = 500.0f},
        {.Position = {1.6f, 0.0f, 0.5f},
         .Scale = 0.6f,
         .Rotation = glm::angleAxis(3.9f, core::Axis::Up),
         .VisibleDistanceM = 500.0f},
    };

    render::RenderScene Apart = MakeScene();
    for (const render::RenderMeshCopy& Place : Places) {
        render::RenderObject Box = MakeBox(EntityPosition + EntityTurn * Place.Position, core::Vec3{Place.Scale});
        Box.Rotation = EntityTurn * Place.Rotation;
        Box.HasLocalMatrix = true;
        Box.LocalMatrix = InModel;
        Apart.Objects.push_back(Box);
    }
    render::RenderScene Together = MakeScene();
    render::RenderObject Box = MakeBox(EntityPosition, core::Vec3{1.0f});
    Box.Rotation = EntityTurn;
    Box.HasLocalMatrix = true;
    Box.LocalMatrix = InModel;
    Box.MeshCopiesIndex = 0u;
    Together.MeshCopies = {MakeCopies(Places)};
    Together.Objects.push_back(Box);

    const render::ImageRgba8 Empty = Stage.Draw(MakeScene());
    const render::ImageRgba8 Expected = Stage.Draw(Apart);
    const u32 ObjectsSubmitted = Stage.TargetRenderer.GetLastFrameStats().InstancesSubmitted;
    const render::ImageRgba8 Drawn = Stage.Draw(Together);

    CHECK(DifferingShare(Empty, Expected) > 0.05);
    CHECK(DifferingShare(Expected, Drawn) < 0.001);
    CHECK(Stage.TargetRenderer.GetLastFrameStats().MeshCopies == 3u);
    CHECK(Stage.TargetRenderer.GetLastFrameStats().InstancesSubmitted == ObjectsSubmitted - 2u);
}

TEST_CASE("Copies further away than they are seen are not drawn", "[render][gpu]") {
    const test::ScopedConsoleSilence Quiet;
    CopyStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("The renderer needs a Vulkan device");
    }
    render::RenderScene Scene = MakeScene();
    render::RenderObject Box = MakeBox({0.0f, 0.0f, -30.0f}, core::Vec3{1.0f});
    Box.MeshCopiesIndex = 0u;
    Scene.MeshCopies = {MakeCopies({
        {.Position = {-1.0f, 0.5f, 0.0f}, .VisibleDistanceM = 60.0f},
        {.Position = {1.0f, 0.5f, 0.0f}, .VisibleDistanceM = 30.0f},
        {.Position = {2.0f, 0.5f, 0.0f}, .VisibleDistanceM = 20.0f},
    })};
    Scene.Objects.push_back(Box);
    const render::ImageRgba8 Drawn = Stage.Draw(Scene);
    // The second one is near enough for its group, but has shrunk to nothing itself.
    CHECK(Stage.TargetRenderer.GetLastFrameStats().MeshCopies == 2u);

    Scene.MeshCopies = {MakeCopies({{.Position = {-1.0f, 0.5f, 0.0f}, .VisibleDistanceM = 60.0f}})};
    CHECK(DifferingShare(Drawn, Stage.Draw(Scene)) == 0.0);
}

TEST_CASE("Wind bends plants from the root up, and their shadows with them", "[render][gpu]") {
    const test::ScopedConsoleSilence Quiet;
    CopyStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("The renderer needs a Vulkan device");
    }
    const auto MakeWindy = [](f32 SpeedMps, const char* Material) {
        render::RenderScene Scene = MakeScene();
        Scene.Wind.VelocityMps = {SpeedMps, 0.0f};
        render::RenderObject Pole = MakeBox({0.0f, 0.0f, 0.0f}, core::Vec3{1.0f}, Material);
        Pole.HasLocalMatrix = true;
        Pole.LocalMatrix = glm::translate(core::Mat4{1.0f}, core::Vec3{0.0f, 1.0f, 0.0f}) *
            glm::scale(core::Mat4{1.0f}, core::Vec3{0.3f, 2.0f, 0.3f});
        Pole.MeshCopiesIndex = 0u;
        Scene.MeshCopies = {MakeCopies({{.VisibleDistanceM = 500.0f}})};
        Scene.Objects.push_back(Pole);
        return Scene;
    };
    const render::ImageRgba8 Still = Stage.Draw(MakeWindy(0.0f, PlantMaterial));
    const render::ImageRgba8 Stiff = Stage.Draw(MakeWindy(10.0f, PlainMaterial));
    const render::ImageRgba8 Bent = Stage.Draw(MakeWindy(10.0f, PlantMaterial));
    CHECK(DifferingShare(Still, Stiff) == 0.0);
    CHECK(DifferingShare(Still, Bent) > 0.01);

    // The pole hides its shadow from the camera; without the pole in the picture only the shadow is left to change.
    const auto ShadowOnly = [&](f32 SpeedMps) {
        render::RenderScene Scene = MakeWindy(SpeedMps, PlantMaterial);
        Scene.Camera.WorldOrigin = core::WorldPosition64{1.2, 0.6, -0.8};
        Scene.Camera.Forward = glm::normalize(core::Vec3{0.05f, -1.0f, -0.05f});
        Scene.Camera.Up = core::Axis::Forward;
        return Stage.Draw(Scene);
    };
    CHECK(DifferingShare(ShadowOnly(0.0f), ShadowOnly(10.0f)) > 0.02);
}

TEST_CASE("Sunlight comes through a leaf from behind", "[render][gpu]") {
    const test::ScopedConsoleSilence Quiet;
    CopyStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("The renderer needs a Vulkan device");
    }
    const auto Middle = [&](const char* Material) {
        render::RenderScene Scene = MakeScene();
        Scene.DirectionToSun = glm::normalize(core::Vec3{0.0f, 0.5f, -1.0f});
        Scene.Environment.SkyIntensity = 0.0f;
        Scene.Objects.push_back(MakeBox({0.0f, 1.0f, 3.0f}, {2.0f, 2.0f, 0.001f}, Material));
        const render::ImageRgba8 Image = Stage.Draw(Scene);
        return MiddleRed(Image);
    };
    CHECK(Middle(LeafMaterial) > Middle(PlainMaterial) + 40);
}

TEST_CASE("Copies throw shadows where the sun is ray traced too", "[render][gpu]") {
    const test::ScopedConsoleSilence Quiet;
    CopyStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("The renderer needs a Vulkan device");
    }
    if (!Stage.TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        SKIP("The device traces no rays");
    }
    const auto FloorUnder = [&](bool AsCopies) {
        render::RenderScene Scene = MakeScene();
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::Taa;
        Scene.PostProcess.RayTracedShadows = true;
        Scene.DirectionToSun = core::Axis::Up;
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.0, 0.0};
        Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -1.0f, -0.01f});
        render::RenderObject Roof = MakeBox({0.0f, 2.0f, 0.0f}, {8.0f, 0.1f, 8.0f});
        if (AsCopies) {
            Roof.MeshCopiesIndex = 0u;
            Scene.MeshCopies = {MakeCopies({{.VisibleDistanceM = 500.0f}})};
        }
        Scene.Objects.push_back(Roof);
        const render::ImageRgba8 Image = Stage.Draw(Scene, 12u);
        return MiddleRed(Image);
    };
    CHECK(std::abs(FloorUnder(true) - FloorUnder(false)) <= 4);
}

TEST_CASE("Snow falls through copies onto the ground, but not through a roof", "[render][gpu]") {
    const test::ScopedConsoleSilence Quiet;
    CopyStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("The renderer needs a Vulkan device");
    }
    const auto FloorUnder = [&](bool AsCopies) {
        render::RenderScene Scene = MakeScene();
        Scene.Weather.SnowCover = 1.0f;
        Scene.Objects.front().MaterialOverridePath = core::StringId::FromText(DarkMaterial);
        Scene.Environment.SunIntensity = 0.0f;
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.0, 0.0};
        Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -1.0f, -0.01f});
        render::RenderObject Roof = MakeBox({0.0f, 2.0f, 0.0f}, {8.0f, 0.1f, 8.0f});
        if (AsCopies) {
            Roof.MeshCopiesIndex = 0u;
            Scene.MeshCopies = {MakeCopies({{.VisibleDistanceM = 500.0f}})};
        }
        Scene.Objects.push_back(Roof);
        const render::ImageRgba8 Image = Stage.Draw(Scene, 12u);
        return MiddleRed(Image);
    };
    const i32 UnderCopies = FloorUnder(true);
    const i32 UnderRoof = FloorUnder(false);
    CAPTURE(UnderCopies, UnderRoof);
    CHECK(UnderCopies > UnderRoof + 20);
}
