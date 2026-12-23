// The camera looks straight down at a floor under a vertical sun. A plate above the camera covers the left half of the
// view, so its edge throws a penumbra as wide as the sun looks from the floor: the height times the width of the sun.

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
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
constexpr f32 ViewWidthM = 1.6f;
constexpr const char* PlainMaterial = "engine://test/plain";
constexpr const char* CutAwayMaterial = "engine://test/cut_away";

[[nodiscard]] render::RenderObject MakePlate(core::Vec3 Center, core::Vec3 Size, const char* Material) {
    render::RenderObject Plate{};
    Plate.MeshKind = render::RenderMeshKind::Box;
    Plate.UseBindlessChecker = false;
    Plate.WaitForAssetLoad = true;
    Plate.MaterialOverridePath = Material;
    Plate.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Plate.Scale = Size;
    return Plate;
}

[[nodiscard]] render::RenderObject MakeCaster(f32 HeightM, const char* Material = PlainMaterial) {
    return MakePlate({-10.0f, HeightM + 0.01f, 0.0f}, {20.0f, 0.02f, 40.0f}, Material);
}

[[nodiscard]] render::RenderScene MakeScene() {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.5, 0.0};
    Scene.Camera.Forward = -core::Axis::Up;
    Scene.Camera.Up = core::Axis::Forward;
    Scene.Camera.AspectRatio = static_cast<f32>(ViewWidth) / static_cast<f32>(ViewHeight);
    Scene.Camera.Orthographic = true;
    Scene.Camera.OrthographicHeight = ViewWidthM / Scene.Camera.AspectRatio;
    Scene.SunDirection = core::Axis::Up;
    Scene.Environment.SunIntensity = 2.0f;
    Scene.PostProcess.AutoExposureEnabled = false;
    // Between its dark and bright ends this one only shifts the light, so the picture still tells how much arrives.
    Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
    Scene.PostProcess.AmbientOcclusion.Enabled = false;
    Scene.Objects.push_back(MakePlate({0.0f, -0.05f, 0.0f}, {40.0f, 0.1f, 40.0f}, PlainMaterial));
    return Scene;
}

struct SunStage {
    test::ScopedTemporaryDirectory Temporary{"plana_sun_shadow_test"};
    platform::VirtualFileSystem Files;
    core::JobSystem Jobs;
    asset::AssetManager Assets;
    render::Renderer TargetRenderer;
    std::vector<asset::MaterialLease> Materials;

    [[nodiscard]] bool Initialize() {
        REQUIRE(Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()}));
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        Materials.push_back(Assets.RegisterMemoryMaterial(PlainMaterial, asset::MaterialAssetData{}));
        asset::MaterialAssetData CutAway{};
        CutAway.Description.AlphaMode = asset::MaterialAlphaMode::Mask;
        CutAway.Description.BaseColorFactor[3] = 0.0f;
        Materials.push_back(Assets.RegisterMemoryMaterial(CutAwayMaterial, std::move(CutAway)));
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

    [[nodiscard]] bool SupportsRayQuery() const {
        return TargetRenderer.GetDevice().GetProperties().SupportsRayQuery;
    }

    // The light of each column of the picture, from the left.
    [[nodiscard]] std::vector<double> DrawColumns(const render::RenderScene& Scene) {
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < 48u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
        std::vector<double> Columns;
        for (u32 X = 0; X < ViewWidth; ++X) {
            Columns.push_back(std::pow(test::MeanLuma(Image, X, 0u, X + 1u, ViewHeight), 2.2));
        }
        return Columns;
    }

    void ShutdownCleanly() {
        const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
        CHECK(Validation.ErrorCount == 0u);
        CHECK(Validation.WarningCount == 0u);
        TargetRenderer.Shutdown();
    }
};

[[nodiscard]] double MeanOf(const std::vector<double>& Columns, u32 First, u32 End) {
    double Sum = 0.0;
    for (u32 X = First; X < End; ++X) {
        Sum += Columns[X];
    }
    return Sum / static_cast<double>(End - First);
}

// The left edge of the view lies in the shade of the caster and the right edge in the sun.
[[nodiscard]] double ShadeOverSun(const std::vector<double>& Columns) {
    return MeanOf(Columns, 0u, 20u) / MeanOf(Columns, ViewWidth - 20u, ViewWidth);
}

// How far it is from where a tenth of the sun arrives to where nine tenths do.
[[nodiscard]] double EdgeWidthM(const std::vector<double>& Columns) {
    const double Shade = MeanOf(Columns, 0u, 20u);
    const double Sun = MeanOf(Columns, ViewWidth - 20u, ViewWidth);
    REQUIRE(Sun > Shade * 1.5);
    const auto IsBetween = [&](double Light) {
        const double Share = (Light - Shade) / (Sun - Shade);
        return Share > 0.1 && Share < 0.9;
    };
    return static_cast<double>(std::ranges::count_if(Columns, IsBetween)) * ViewWidthM / ViewWidth;
}

}  // namespace

TEST_CASE("The edge of a sun shadow is as wide as the sun looks from the ground", "[render][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SunStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sun shadow width test");
    }
    if (!Stage.SupportsRayQuery()) {
        Stage.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so sun shadows come from the shadow maps");
    }
    const auto WidthUnder = [&](f32 HeightM) {
        render::RenderScene Scene = MakeScene();
        Scene.Objects.push_back(MakeCaster(HeightM));
        return EdgeWidthM(Stage.DrawColumns(Scene));
    };
    // Between a tenth and nine tenths of a disc lie 0.687 of its width.
    constexpr double SunWidthPerMeter = 0.00925;
    constexpr double EdgeShare = 0.687;
    const double Near = WidthUnder(0.6f);
    const double Middle = WidthUnder(20.0f);
    const double Far = WidthUnder(60.0f);
    INFO("edge width under 0.6 m " << Near << ", 20 m " << Middle << ", 60 m " << Far);
    CHECK(Near <= 0.015);
    CHECK(Middle == Catch::Approx(20.0 * SunWidthPerMeter * EdgeShare).epsilon(0.2));
    CHECK(Far == Catch::Approx(60.0 * SunWidthPerMeter * EdgeShare).epsilon(0.2));
    Stage.ShutdownCleanly();
}

TEST_CASE("Sun shadows leave out what is cut away and what casts none", "[render][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SunStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sun shadow caster test");
    }
    const bool RayTraced = GENERATE(true, false);
    const auto ShadeUnder = [&](const render::RenderObject& Caster) {
        render::RenderScene Scene = MakeScene();
        Scene.PostProcess.RayTracedSunShadows = RayTraced;
        Scene.Objects.push_back(Caster);
        return ShadeOverSun(Stage.DrawColumns(Scene));
    };
    render::RenderObject Unshadowed = MakeCaster(5.0f);
    Unshadowed.CastShadows = false;
    INFO("ray traced " << RayTraced);
    CHECK(ShadeUnder(MakeCaster(5.0f)) < 0.6);
    CHECK(ShadeUnder(MakeCaster(5.0f, CutAwayMaterial)) > 0.98);
    CHECK(ShadeUnder(Unshadowed) > 0.98);
    Stage.ShutdownCleanly();
}

TEST_CASE("Mesh particles throw a sun shadow for as long as they live", "[render][shadow][particles]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SunStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle sun shadow test");
    }
    const bool RayTraced = GENERATE(true, false);
    render::RenderScene Scene = MakeScene();
    Scene.PostProcess.RayTracedSunShadows = RayTraced;
    render::RenderParticleEmitter Chunks{};
    Chunks.Key = 1u;
    Chunks.MaxParticles = 8u;
    Chunks.MeshPath = "engine://primitives/box";
    Chunks.LifetimeSec = core::Vec2{4.0f, 4.0f};
    Chunks.SizeM = core::Vec2{20.0f, 20.0f};
    Scene.ParticleEmitters.push_back(Chunks);
    // A block whose bottom hangs above the camera, over the left half of the view.
    const render::RenderParticleSpawn Block{
        .EmitterKey = Chunks.Key,
        .Count = 1u,
        .Origin = core::WorldPosition64{-10.0, 15.0, 0.0},
    };
    const auto ShadeAfter = [&](f32 Seconds, std::vector<render::RenderParticleSpawn> Spawns) {
        // The frames that draw the picture share this number, so only the first of them moves the particles.
        ++Scene.ParticleFrame;
        Scene.ParticleSteps = {render::RenderParticleStep{.DeltaSec = Seconds, .Spawns = std::move(Spawns)}};
        return ShadeOverSun(Stage.DrawColumns(Scene));
    };
    INFO("ray traced " << RayTraced);
    CHECK(ShadeAfter(0.0f, {}) > 0.98);
    CHECK(ShadeAfter(0.0f, {Block}) < 0.6);
    CHECK(ShadeAfter(5.0f, {}) > 0.98);
    Stage.ShutdownCleanly();
}

TEST_CASE("Without rays or TAA the sun shadow comes from the shadow maps", "[render][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SunStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sun shadow fallback test");
    }
    const auto CheckShadow = [&](render::AntiAliasingMode AntiAliasing, bool RayTraced, bool ExpectsRays) {
        render::RenderScene Scene = MakeScene();
        Scene.PostProcess.AntiAliasing = AntiAliasing;
        Scene.PostProcess.RayTracedSunShadows = RayTraced;
        Scene.Objects.push_back(MakeCaster(5.0f));
        CHECK(ShadeOverSun(Stage.DrawColumns(Scene)) < 0.6);
        CHECK(test::GraphHasPass(Stage.TargetRenderer, "SunVisibilityTracePass") == ExpectsRays);
    };
    CheckShadow(render::AntiAliasingMode::Taa, true, Stage.SupportsRayQuery());
    CheckShadow(render::AntiAliasingMode::Taa, false, false);
    CheckShadow(render::AntiAliasingMode::Fxaa, true, false);
    Stage.ShutdownCleanly();
}
