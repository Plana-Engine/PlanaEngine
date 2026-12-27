#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobPool.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

// One toon sphere, 40 pixels wide around (80, 60), seen from +Z.
struct FabricStage {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Temporary{"plana_toon_fabric_test"};
    platform::VirtualFileSystem Files;
    core::JobPool Jobs;
    asset::AssetManager Assets;
    render::Renderer TargetRenderer;

    [[nodiscard]] bool Initialize() {
        Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        render::RendererConfig Config{};
        Config.Width = 160;
        Config.Height = 120;
        Config.EnableValidation = true;
        Config.EnableSwapchain = false;
        Config.EnableReadback = true;
        Config.Files = &Files;
        Config.Assets = &Assets;
        return static_cast<bool>(TargetRenderer.Initialize(Config));
    }

    [[nodiscard]] render::ImageRgba8 Draw(
        const char* Key,
        asset::MaterialBinaryDescription Description,
        core::Vec3 DirectionToSun
    ) {
        asset::MaterialAssetData Fabric{};
        Fabric.Description = Description;
        Fabric.Description.ShadingModel = asset::ShadingModelId::Toon;
        Fabric.Description.PartRole = asset::MaterialPartRole::Cloth;
        Fabric.Description.ToonParams = {0.0f, 0.0f, 0.0f, 1.0f};
        const asset::MaterialLease Lease = Assets.RegisterMemoryMaterial(Key, std::move(Fabric));
        render::RenderScene Scene{};
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 3.0};
        Scene.Camera.Forward = core::Axis::Forward;
        Scene.Camera.AspectRatio = 160.0f / 120.0f;
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
        Scene.PostProcess.AutoExposureEnabled = false;
        Scene.DirectionToSun = glm::normalize(DirectionToSun);
        Scene.Environment.SunIntensity = 20.0f;
        Scene.Toon.Shading.Rim.Strength = 0.0f;
        Scene.Toon.Shading.Shine.FabricRoughnessLookBlend = 1.0f;
        render::RenderObject Ball{};
        Ball.MeshKind = render::RenderMeshKind::Sphere;
        Ball.MaterialOverridePath = core::StringId::FromText(Key);
        Ball.UseBindlessChecker = false;
        Ball.WaitForAssetLoad = true;
        Scene.Objects.push_back(Ball);
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < 3u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    }

    void Finish() {
        CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
        TargetRenderer.Shutdown();
    }
};

// The largest brightness step between neighboring pixels, as a share of the whole range.
double SteepestStep(const render::ImageRgba8& Image) {
    double Lowest = 1.0;
    double Highest = 0.0;
    double Steepest = 0.0;
    double Previous = -1.0;
    for (u32 X = 68u; X < 92u; ++X) {
        const double Luma = test::MeanLuma(Image, X, 59u, X + 1u, 61u);
        Lowest = std::min(Lowest, Luma);
        Highest = std::max(Highest, Luma);
        if (Previous >= 0.0) {
            Steepest = std::max(Steepest, std::abs(Luma - Previous));
        }
        Previous = Luma;
    }
    REQUIRE(Highest > Lowest + 0.05);
    return Steepest / (Highest - Lowest);
}

}  // namespace

TEST_CASE("A stocking shows skin in the middle of a leg and its own color at the sides", "[render][toon]") {
    FabricStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping toon stocking test");
    }
    const auto DrawStocking = [&](const char* Key, f32 Showing) {
        asset::MaterialBinaryDescription Fabric{};
        Fabric.BaseColorFactor = {0.02f, 0.02f, 0.02f, 1.0f};
        Fabric.SkinUnderFabric = {0.8f, 0.5f, 0.4f, Showing};
        return Stage.Draw(Key, Fabric, core::Vec3{0.0f, 0.0f, 1.0f});
    };
    const render::ImageRgba8 Opaque = DrawStocking("engine://test/opaque", 0.0f);
    const render::ImageRgba8 Sheer = DrawStocking("engine://test/sheer", 0.5f);
    const auto Middle = [](const render::ImageRgba8& Image) {
        return test::MeanLuma(Image, 78u, 58u, 82u, 62u);
    };
    const auto Side = [](const render::ImageRgba8& Image) {
        return test::MeanLuma(Image, 97u, 58u, 99u, 62u);
    };
    INFO("middle " << Middle(Opaque) << " -> " << Middle(Sheer) << ", side " << Side(Opaque) << " -> " << Side(Sheer));
    CHECK(Middle(Sheer) > Middle(Opaque) + 0.2);
    CHECK(Side(Sheer) < Middle(Sheer) * 0.8);
    Stage.Finish();
}

TEST_CASE("Rough cloth has a softer shade edge than smooth cloth", "[render][toon]") {
    FabricStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping toon cloth test");
    }
    const auto DrawCloth = [&](const char* Key, f32 Roughness) {
        asset::MaterialBinaryDescription Fabric{};
        Fabric.BaseColorFactor = {0.3f, 0.3f, 0.3f, 1.0f};
        Fabric.RoughnessFactor = Roughness;
        Fabric.ToonFlags = asset::MaterialToonFlags::FabricSheen;
        return Stage.Draw(Key, Fabric, core::Vec3{1.0f, 0.0f, 0.3f});
    };
    const double Smooth = SteepestStep(DrawCloth("engine://test/smooth", 0.35f));
    const double Rough = SteepestStep(DrawCloth("engine://test/rough", 0.95f));
    INFO("steepest step: smooth " << Smooth << ", rough " << Rough);
    CHECK(Rough < Smooth * 0.6);
    Stage.Finish();
}
