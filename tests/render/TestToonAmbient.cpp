#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <utility>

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

TEST_CASE(
    "Toon clothes and skin show where light comes from, and toon hair takes ambient light evenly",
    "[render][toon]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Temporary("plana_toon_ambient_test");
    platform::VirtualFileSystem Files;
    Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Files, Jobs));
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 160;
    Config.Height = 120;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    Config.Files = &Files;
    Config.Assets = &Assets;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping toon ambient light test");
    }

    const auto RegisterToon = [&](const char* Key, asset::MaterialPartRole Role, f32 ShadingShift = 0.0f) {
        asset::MaterialAssetData Material{};
        Material.Description.ShadingModel = asset::ShadingModelId::Toon;
        Material.Description.PartRole = Role;
        Material.Description.ShadingShift = ShadingShift;
        return Assets.RegisterMemoryMaterial(Key, std::move(Material));
    };
    const asset::MaterialLease Cloth = RegisterToon("engine://test/cloth", asset::MaterialPartRole::Cloth);
    const asset::MaterialLease Skin = RegisterToon("engine://test/skin", asset::MaterialPartRole::Skin);
    const asset::MaterialLease Hair = RegisterToon("engine://test/hair", asset::MaterialPartRole::Hair);

    // A ramp that never darkens, as VRoid characters have it.
    const asset::MaterialLease AlwaysLit =
        RegisterToon("engine://test/always_lit", asset::MaterialPartRole::Cloth, 1.0f);

    const auto RenderBall = [&](const char* MaterialPath, std::optional<core::Vec3> DirectionToSun) {
        render::RenderScene Scene{};
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 3.0};
        Scene.Camera.Forward = core::Axis::Forward;
        Scene.Camera.AspectRatio = 160.0f / 120.0f;
        Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
        Scene.PostProcess.AutoExposureEnabled = false;
        Scene.Toon.Shading.RimEnabled = false;
        Scene.Toon.Shading.HairSpecularStrength = 0.0f;
        Scene.Toon.Shading.HairSecondaryStrength = 0.0f;
        if (DirectionToSun) {
            Scene.DirectionToSun = *DirectionToSun;
            Scene.Environment.SunIntensity = 3.0f;
        }
        render::RenderObject Ball{};
        Ball.MeshKind = render::RenderMeshKind::Sphere;
        Ball.MaterialOverridePath = core::StringId::FromText(MaterialPath);
        Ball.UseBindlessChecker = false;
        Ball.WaitForAssetLoad = true;
        Ball.TintColor = core::Vec4{0.5f, 0.5f, 0.5f, 1.0f};
        Scene.Objects.push_back(Ball);
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < 3u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        test::SaveTestImage("toon_ambient_ball", Image);
        return Image;
    };

    // How much brighter the top of a ball is than its bottom under a bright sky, with no sun.
    const auto TopOverBottom = [&](const char* MaterialPath) {
        const render::ImageRgba8 Image = RenderBall(MaterialPath, std::nullopt);
        return test::MeanLuma(Image, 76u, 45u, 84u, 49u) / test::MeanLuma(Image, 76u, 71u, 84u, 75u);
    };
    const double ClothContrast = TopOverBottom("engine://test/cloth");
    const double SkinContrast = TopOverBottom("engine://test/skin");
    const double HairContrast = TopOverBottom("engine://test/hair");
    CAPTURE(ClothContrast, SkinContrast, HairContrast);
    CHECK(ClothContrast > 1.1);
    CHECK(SkinContrast > 1.1);
    CHECK(HairContrast < 1.05);

    // The side of a character away from the sun is in its own shadow, whatever its material's shade settings say.
    const auto CenterWithSun = [&](const core::Vec3& DirectionToSun) {
        return test::MeanLuma(RenderBall("engine://test/always_lit", DirectionToSun), 76u, 56u, 84u, 64u);
    };
    const double FrontSun = CenterWithSun(core::Vec3{0.0f, 0.0f, 1.0f});
    const double BackSun = CenterWithSun(core::Vec3{0.0f, 0.0f, -1.0f});
    CAPTURE(FrontSun, BackSun);
    CHECK(BackSun < FrontSun * 0.7);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}
