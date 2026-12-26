#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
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

namespace {

[[nodiscard]] f64 LinearFromSrgb(u8 Encoded) {
    const f64 Value = Encoded / 255.0;
    return Value <= 0.04045 ? Value / 12.92 : std::pow((Value + 0.055) / 1.055, 2.4);
}

// Red and green light that the second image has more than the first, where that is most.
[[nodiscard]] std::array<f64, 2> BrightestGain(const render::ImageRgba8& Before, const render::ImageRgba8& After) {
    std::array<f64, 2> Gain{0.0, 0.0};
    for (usize Offset = 0; Offset < Before.Pixels.size(); Offset += 4u) {
        const f64 Red = LinearFromSrgb(After.Pixels[Offset]) - LinearFromSrgb(Before.Pixels[Offset]);
        if (Red > Gain[0]) {
            Gain = {Red, LinearFromSrgb(After.Pixels[Offset + 1u]) - LinearFromSrgb(Before.Pixels[Offset + 1u])};
        }
    }
    return Gain;
}

}  // namespace

TEST_CASE("The highlight ring of toon hair takes half of the hair color", "[render][toon]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Temporary("plana_toon_hair_test");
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
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping toon hair test");
    }

    const auto RegisterHair = [&](const char* Key, f32 SpecularScale) {
        asset::MaterialAssetData Hair{};
        Hair.Description.ShadingModel = asset::ShadingModelId::Toon;
        Hair.Description.PartRole = asset::MaterialPartRole::Hair;
        Hair.Description.ToonParams = {0.0f, 0.0f, SpecularScale, 1.0f};
        return Assets.RegisterMemoryMaterial(Key, std::move(Hair));
    };
    const asset::MaterialLease Plain = RegisterHair("engine://test/hair", 1.0f);
    const asset::MaterialLease Painted = RegisterHair("engine://test/painted_hair", 0.0f);

    const auto DrawHair = [&](const char* MaterialPath) {
        render::RenderScene Scene{};
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 3.0};
        Scene.Camera.Forward = core::Axis::Forward;
        Scene.Camera.AspectRatio = 160.0f / 120.0f;
        Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
        Scene.PostProcess.AutoExposureEnabled = false;
        Scene.Toon.Shading.HairShine.Strength = 1.0f;
        Scene.Toon.Shading.HairShine.SecondaryStrength = 0.0f;
        render::RenderObject Head{};
        Head.MeshKind = render::RenderMeshKind::Sphere;
        Head.MaterialOverridePath = core::StringId::FromText(MaterialPath);
        Head.UseBindlessChecker = false;
        Head.WaitForAssetLoad = true;
        Head.TintColor = core::Vec4{0.2f, 0.0f, 0.0f, 1.0f};
        Scene.Objects.push_back(Head);
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < 3u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    };
    const std::array<f64, 2> Ring =
        BrightestGain(DrawHair("engine://test/painted_hair"), DrawHair("engine://test/hair"));
    INFO("the ring adds red " << Ring[0] << ", green " << Ring[1]);
    CHECK(Ring[0] > 0.1);
    CHECK(Ring[1] > Ring[0] * 0.3);
    CHECK(Ring[1] < Ring[0] * 0.8);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}
