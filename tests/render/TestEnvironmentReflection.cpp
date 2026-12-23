#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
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

constexpr f64 MetalReflectance = 0.3;

// The share of an even light that GGX microfacets of roughness 1 reflect once: the height-correlated Smith form and
// Schlick's Fresnel, summed over the hemisphere. At roughness 1 the facets point everywhere alike (D = 1 / pi).
[[nodiscard]] f64 ReflectOnceAtFullRoughness(f64 NdotV) {
    constexpr i32 Steps = 400;
    const f64 ViewX = std::sqrt(1.0 - NdotV * NdotV);
    f64 Sum = 0.0;
    for (i32 Row = 0; Row < Steps; ++Row) {
        const f64 NdotL = (Row + 0.5) / Steps;
        const f64 LightRadius = std::sqrt(1.0 - NdotL * NdotL);
        for (i32 Column = 0; Column < Steps; ++Column) {
            const f64 Azimuth = 2.0 * std::numbers::pi * (Column + 0.5) / Steps;
            const f64 VdotL = ViewX * LightRadius * std::cos(Azimuth) + NdotV * NdotL;
            const f64 VdotH = std::sqrt((1.0 + VdotL) * 0.5);
            const f64 Fresnel = MetalReflectance + (1.0 - MetalReflectance) * std::pow(1.0 - VdotH, 5.0);
            const f64 Visibility = 0.5 / (NdotL + NdotV);
            Sum += Fresnel * Visibility * NdotL / std::numbers::pi;
        }
    }
    return Sum * 2.0 * std::numbers::pi / (Steps * Steps);
}

}  // namespace

TEST_CASE("A rough metal seen at a shallow angle reflects as much sky as its microfacets do", "[render][pbr]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Temporary("plana_environment_reflection_test");
    platform::VirtualFileSystem Files;
    REQUIRE(Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()}));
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
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping environment reflection test");
    }

    asset::MaterialAssetData Metal{};
    Metal.Description.MetallicFactor = 1.0f;
    Metal.Description.RoughnessFactor = 1.0f;
    const asset::MaterialLease MetalLease = Assets.RegisterMemoryMaterial("engine://test/metal", std::move(Metal));

    constexpr f32 NdotV = 0.1f;
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, -NdotV, -std::sqrt(1.0f - NdotV * NdotV)};
    Scene.Camera.FovYRadians = glm::radians(5.0f);
    Scene.Camera.AspectRatio = 160.0f / 120.0f;
    Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.PostProcess.AmbientOcclusion.Enabled = false;
    Scene.Environment.SunIntensity = 0.0f;
    render::RenderObject Floor{};
    Floor.MeshKind = render::RenderMeshKind::Box;
    Floor.MaterialOverridePath = "engine://test/metal";
    Floor.UseBindlessChecker = false;
    Floor.WaitForAssetLoad = true;
    Floor.WorldPosition = core::WorldPosition64{0.0, -0.5, 0.0};
    Floor.Scale = core::Vec3{200.0f, 1.0f, 200.0f};
    Floor.TintColor = core::Vec4{core::Vec3{static_cast<f32>(MetalReflectance)}, 1.0f};

    const auto CenterLuma = [&](f32 CompensationEv) {
        Scene.PostProcess.ExposureCompensationEv = CompensationEv;
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < 3u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
        return plana::test::MeanLuma(Image, 78, 58, 82, 62);
    };

    Scene.Objects = {Floor};
    const f64 FloorLuma = CenterLuma(0.0f);
    REQUIRE(FloorLuma > 0.2);
    REQUIRE(FloorLuma < 0.8);
    // White metal reflects everything, so the exposure that shows it as bright as the floor tells the floor's share.
    Floor.TintColor = core::Vec4{1.0f};
    Scene.Objects = {Floor};
    f32 DarkEv = -4.0f;
    f32 BrightEv = 0.0f;
    for (u32 Step = 0; Step < 10u; ++Step) {
        const f32 MiddleEv = (DarkEv + BrightEv) * 0.5f;
        (CenterLuma(MiddleEv) < FloorLuma ? DarkEv : BrightEv) = MiddleEv;
    }
    const f64 Reflected = std::exp2(static_cast<f64>((DarkEv + BrightEv) * 0.5f));
    const f64 ReflectedOnce = ReflectOnceAtFullRoughness(static_cast<f64>(NdotV));
    INFO("reflected " << Reflected << " of the light, once-reflected light alone " << ReflectedOnce);
    // Light that bounces between the facets first adds a little.
    CHECK(Reflected > ReflectedOnce * 0.98);
    CHECK(Reflected < ReflectedOnce * 1.15);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}
