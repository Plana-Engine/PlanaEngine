// The camera looks straight down at a floor under an even sky. A block covers the left half of the view, so the floor
// beside it is occluded.

#include <catch2/catch_test_macros.hpp>
#include <cmath>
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
constexpr const char* BrightMaterial = "engine://test/bright";
constexpr const char* DarkMaterial = "engine://test/dark";

[[nodiscard]] render::RenderObject MakeBox(core::Vec3 Center, core::Vec3 Size, const char* Material) {
    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WaitForAssetLoad = true;
    Box.MaterialOverridePath = Material;
    Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Box.Scale = Size;
    return Box;
}

[[nodiscard]] asset::MaterialAssetData MakeMatte(f32 Albedo) {
    asset::MaterialAssetData Matte{};
    for (u32 Channel = 0; Channel < 3u; ++Channel) {
        Matte.Description.BaseColorFactor[Channel] = Albedo;
    }
    Matte.Description.MetallicFactor = 0.0f;
    Matte.Description.RoughnessFactor = 1.0f;
    return Matte;
}

[[nodiscard]] render::RenderScene MakeScene(const char* Material, bool Occlusion) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 2.0, 0.0};
    Scene.Camera.Forward = -core::Axis::Up;
    Scene.Camera.Up = core::Axis::Forward;
    Scene.Camera.AspectRatio = static_cast<f32>(ViewWidth) / static_cast<f32>(ViewHeight);
    Scene.Camera.Orthographic = true;
    Scene.Camera.OrthographicHeight = 1.5f;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.IblIntensity = 0.5f;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
    Scene.PostProcess.AmbientOcclusion.Enabled = Occlusion;
    Scene.Objects.push_back(MakeBox({0.0f, -0.05f, 0.0f}, {40.0f, 0.1f, 40.0f}, Material));
    // Its top, all the camera sees of it, lies within the radius of the occlusion.
    Scene.Objects.push_back(MakeBox({-10.0f, 0.15f, 0.0f}, {20.0f, 0.3f, 40.0f}, Material));
    return Scene;
}

struct Stage {
    test::ScopedTemporaryDirectory Temporary{"plana_ambient_occlusion_test"};
    platform::VirtualFileSystem Files;
    core::JobSystem Jobs;
    asset::AssetManager Assets;
    std::vector<asset::MaterialLease> Materials;
    render::Renderer Renderer;

    [[nodiscard]] bool Start() {
        Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        Materials.push_back(Assets.RegisterMemoryMaterial(BrightMaterial, MakeMatte(0.9f)));
        Materials.push_back(Assets.RegisterMemoryMaterial(DarkMaterial, MakeMatte(0.2f)));
        render::RendererConfig Config{};
        Config.Width = ViewWidth;
        Config.Height = ViewHeight;
        Config.EnableValidation = true;
        Config.EnableSwapchain = false;
        Config.EnableReadback = true;
        Config.Files = &Files;
        Config.Assets = &Assets;
        return Renderer.Initialize(Config);
    }

    [[nodiscard]] render::ImageRgba8 Draw(const render::RenderScene& Scene, u32 Frames) {
        Renderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            REQUIRE(Renderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(Renderer.ReadLastFrameImage(Image));
        return Image;
    }

    void Finish() {
        const rhi::ValidationStats Validation = Renderer.GetDevice().GetValidationStats();
        CHECK(Validation.ErrorCount == 0u);
        CHECK(Validation.WarningCount == 0u);
        Renderer.Shutdown();
    }
};

}  // namespace

TEST_CASE("Occlusion takes less light from a bright floor than from a dark one", "[render][ambient_occlusion]") {
    const test::ScopedConsoleSilence Silence;
    Stage Studio;
    if (!Studio.Start()) {
        PLANA_TEST_GPU_UNAVAILABLE("Vulkan device unavailable.");
    }

    // The light of the floor right beside the block.
    const auto DrawFloor = [&](const char* Material, bool Occlusion) {
        const render::ImageRgba8 Image = Studio.Draw(MakeScene(Material, Occlusion), 32u);
        const u32 Edge = ViewWidth / 2u;
        return std::pow(test::MeanLuma(Image, Edge + 4u, 0u, Edge + 16u, ViewHeight), 2.2);
    };

    const double BrightLeft = DrawFloor(BrightMaterial, true) / DrawFloor(BrightMaterial, false);
    const double DarkLeft = DrawFloor(DarkMaterial, true) / DrawFloor(DarkMaterial, false);
    INFO("light left beside the block: bright floor " << BrightLeft << ", dark floor " << DarkLeft);
    CHECK(DarkLeft < 0.8);
    CHECK(BrightLeft < 1.0);
    CHECK(BrightLeft > DarkLeft + 0.05);

    Studio.Finish();
}

TEST_CASE("Occlusion is even along a wall and leaves with it", "[render][ambient_occlusion]") {
    const test::ScopedConsoleSilence Silence;
    Stage Studio;
    if (!Studio.Start()) {
        PLANA_TEST_GPU_UNAVAILABLE("Vulkan device unavailable.");
    }
    render::RenderScene Walled = MakeScene(DarkMaterial, true);
    Walled.PostProcess.AntiAliasing = render::AntiAliasingMode::Taa;
    render::RenderScene Open = Walled;
    Open.Objects.pop_back();

    const render::ImageRgba8 Occluded = Studio.Draw(Walled, 16u);
    // Every pixel of a column is as far from the wall, so all it can differ by is noise.
    const u32 Edge = ViewWidth / 2u;
    double Noise = 0.0;
    for (u32 X = Edge + 4u; X < Edge + 68u; ++X) {
        const double Mean = test::MeanLuma(Occluded, X, 40u, X + 1u, ViewHeight - 40u);
        for (u32 Y = 40u; Y < ViewHeight - 40u; ++Y) {
            const double Difference = test::MeanLuma(Occluded, X, Y, X + 1u, Y + 1u) - Mean;
            Noise += Difference * Difference;
        }
    }
    Noise = std::sqrt(Noise / (64.0 * static_cast<double>(ViewHeight - 80u))) * 255.0;

    const auto FloorLuma = [&](const render::ImageRgba8& Image) {
        return test::MeanLuma(Image, Edge + 4u, 0u, Edge + 16u, ViewHeight);
    };
    const double Before = FloorLuma(Occluded);
    const double Soon = FloorLuma(Studio.Draw(Open, 8u));
    const double After = FloorLuma(Studio.Draw(Open, 64u));
    WARN("noise " << Noise << " of 255, floor " << Before << " -> " << Soon << " -> " << After);
    CHECK(After > Before);
    CHECK(Soon - Before > 0.8 * (After - Before));

    Studio.Finish();
}
