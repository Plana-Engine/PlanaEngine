// The camera looks straight down at a floor under a vertical sun or a panel. A plate above the camera covers the left
// half of the view, so its edge throws a penumbra as wide as the light looks from the floor.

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
constexpr const char* GlossyMaterial = "engine://test/glossy";

[[nodiscard]] render::RenderObject MakePlate(core::Vec3 Center, core::Vec3 Size, const char* Material) {
    render::RenderObject Plate{};
    Plate.MeshKind = render::RenderMeshKind::Box;
    Plate.UseBindlessChecker = false;
    Plate.WaitForAssetLoad = true;
    Plate.MaterialOverridePath = core::StringId::FromText(Material);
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
    Scene.DirectionToSun = core::Axis::Up;
    Scene.Environment.SunIntensity = 2.0f;
    Scene.PostProcess.AutoExposureEnabled = false;
    // Between its dark and bright ends this one only shifts the light, so the picture still tells how much arrives.
    Scene.PostProcess.ToneMapper = render::ToneMapOperator::Neutral;
    Scene.PostProcess.AmbientOcclusion.Enabled = false;
    Scene.Objects.push_back(MakePlate({0.0f, -0.05f, 0.0f}, {40.0f, 0.1f, 40.0f}, PlainMaterial));
    return Scene;
}

// A rectangle that shines straight down.
[[nodiscard]] render::RenderLocalLight MakePanel(core::Vec3 Center, core::Vec2 HalfSizeM, core::Vec3 Radiance) {
    render::RenderLocalLight Panel{};
    Panel.Type = render::RenderLocalLightType::Rect;
    Panel.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Panel.Direction = -core::Axis::Up;
    Panel.Color = Radiance;
    Panel.RectHalfSizeM = HalfSizeM;
    Panel.RangeM = 60.0f;
    Panel.CastShadows = true;
    return Panel;
}

constexpr f32 PanelHeightM = 8.0f;
constexpr f32 PanelWidthM = 1.0f;

// Only a panel above the middle of the view lights the floor.
[[nodiscard]] render::RenderScene MakePanelScene() {
    render::RenderScene Scene = MakeScene();
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.SkyIntensity = 0.0f;
    Scene.LocalLights.push_back(
        MakePanel({0.0f, PanelHeightM, 0.0f}, {0.5f * PanelWidthM, 0.5f * PanelWidthM}, core::Vec3{160.0f})
    );
    return Scene;
}

struct ShadowStage {
    test::ScopedTemporaryDirectory Temporary{"plana_sun_shadow_test"};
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
        asset::MaterialAssetData CutAway{};
        CutAway.Description.AlphaMode = asset::MaterialAlphaMode::Mask;
        CutAway.Description.BaseColorFactor[3] = 0.0f;
        Materials.push_back(Assets.RegisterMemoryMaterial(CutAwayMaterial, std::move(CutAway)));
        asset::MaterialAssetData Glossy{};
        Glossy.Description.RoughnessFactor = 0.2f;
        Materials.push_back(Assets.RegisterMemoryMaterial(GlossyMaterial, std::move(Glossy)));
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

    [[nodiscard]] render::ImageRgba8 Draw(const render::RenderScene& Scene) {
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < 48u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    }

    // The light of each column of the picture, from the left.
    [[nodiscard]] std::vector<double> DrawColumns(const render::RenderScene& Scene) {
        const render::ImageRgba8 Image = Draw(Scene);
        std::vector<double> Columns;
        Columns.reserve(ViewWidth);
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

// The left edge of the view lies in the shade of the caster and the right edge in the light.
[[nodiscard]] double ShadeOverLit(const std::vector<double>& Columns) {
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
    ShadowStage Stage;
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
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sun shadow caster test");
    }
    const bool RayTraced = GENERATE(true, false);
    const auto ShadeUnder = [&](const render::RenderObject& Caster) {
        render::RenderScene Scene = MakeScene();
        Scene.PostProcess.RayTracedShadows = RayTraced;
        Scene.Objects.push_back(Caster);
        return ShadeOverLit(Stage.DrawColumns(Scene));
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
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle sun shadow test");
    }
    const bool RayTraced = GENERATE(true, false);
    render::RenderScene Scene = MakeScene();
    Scene.PostProcess.RayTracedShadows = RayTraced;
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
    const auto ShadeAfter = [&](f32 DeltaSec, std::vector<render::RenderParticleSpawn> Spawns) {
        // The frames that draw the picture share this number, so only the first of them moves the particles.
        ++Scene.ParticleFrame;
        Scene.ParticleSteps = {render::RenderParticleStep{.DeltaSec = DeltaSec, .Spawns = std::move(Spawns)}};
        return ShadeOverLit(Stage.DrawColumns(Scene));
    };
    INFO("ray traced " << RayTraced);
    CHECK(ShadeAfter(0.0f, {}) > 0.98);
    CHECK(ShadeAfter(0.0f, {Block}) < 0.6);
    CHECK(ShadeAfter(5.0f, {}) > 0.98);
    Stage.ShutdownCleanly();
}

TEST_CASE("Without rays or TAA the sun shadow comes from the shadow maps", "[render][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sun shadow fallback test");
    }
    const auto CheckShadow = [&](render::AntiAliasingMode AntiAliasing, bool RayTraced, bool ExpectsRays) {
        render::RenderScene Scene = MakeScene();
        Scene.PostProcess.AntiAliasing = AntiAliasing;
        Scene.PostProcess.RayTracedShadows = RayTraced;
        Scene.Objects.push_back(MakeCaster(5.0f));
        CHECK(ShadeOverLit(Stage.DrawColumns(Scene)) < 0.6);
        CHECK(test::GraphHasPass(Stage.TargetRenderer, "SunVisibilityTracePass") == ExpectsRays);
    };
    CheckShadow(render::AntiAliasingMode::Taa, true, Stage.SupportsRayQuery());
    CheckShadow(render::AntiAliasingMode::Taa, false, false);
    CheckShadow(render::AntiAliasingMode::Fxaa, true, false);
    Stage.ShutdownCleanly();
}

TEST_CASE("The edge of a sun shadow map shows no steps of its texels", "[render][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sun shadow step test");
    }
    render::RenderScene Scene = MakeScene();
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.Environment.ShadowMapResolution = 256u;
    render::RenderObject Caster = MakeCaster(0.6f);
    Caster.Rotation = glm::angleAxis(0.2f, core::Axis::Up);
    Scene.Objects.push_back(Caster);
    const render::ImageRgba8 Image = Stage.Draw(Scene);

    test::SaveTestImage("sun_shadow_map_edge", Image);
    // Where each row reaches a tenth of the sun. On a straight edge these points lie on a line.
    std::vector<double> EdgeX;
    for (u32 Y = 0; Y < ViewHeight; ++Y) {
        const auto LightAt = [&](u32 X) {
            return std::pow(test::MeanLuma(Image, X, Y, X + 1u, Y + 1u), 2.2);
        };
        const double Shade = LightAt(0u);
        const double Threshold = Shade + 0.1 * (LightAt(ViewWidth - 1u) - Shade);
        REQUIRE(Threshold > Shade);
        u32 X = 1u;
        while (LightAt(X) < Threshold) {
            ++X;
        }
        const double Before = LightAt(X - 1u);
        EdgeX.push_back(X - 1.0 + (Threshold - Before) / (LightAt(X) - Before));
    }
    const double MiddleX = MeanOf(EdgeX, 0u, ViewHeight);
    const double MiddleY = 0.5 * (ViewHeight - 1.0);
    double SumXY = 0.0;
    double SumYY = 0.0;
    for (u32 Y = 0; Y < ViewHeight; ++Y) {
        SumXY += (EdgeX[Y] - MiddleX) * (Y - MiddleY);
        SumYY += (Y - MiddleY) * (Y - MiddleY);
    }
    double SquaredError = 0.0;
    for (u32 Y = 0; Y < ViewHeight; ++Y) {
        SquaredError += std::pow(EdgeX[Y] - MiddleX - SumXY / SumYY * (Y - MiddleY), 2.0);
    }
    const double OffLinePixels = std::sqrt(SquaredError / ViewHeight);
    INFO("the edge is " << OffLinePixels << " pixels off a straight line");
    CHECK(OffLinePixels < 0.75);
    Stage.ShutdownCleanly();
}

TEST_CASE("The edge of a panel's shadow is as wide as the panel looks from the caster", "[render][shadow][lights]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping panel shadow width test");
    }
    if (!Stage.SupportsRayQuery()) {
        Stage.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so panel shadows come from the shadow maps");
    }
    const auto WidthUnder = [&](f32 HeightM) {
        render::RenderScene Scene = MakePanelScene();
        Scene.Objects.push_back(MakeCaster(HeightM));
        return EdgeWidthM(Stage.DrawColumns(Scene));
    };
    // The light of a square panel grows evenly across the penumbra.
    const auto ExpectedWidth = [](double HeightM) {
        return 0.8 * PanelWidthM * HeightM / (PanelHeightM - HeightM);
    };
    const double Near = WidthUnder(0.6f);
    const double Far = WidthUnder(2.0f);
    INFO("edge width under 0.6 m " << Near << ", 2 m " << Far);
    CHECK(Near == Catch::Approx(ExpectedWidth(0.6)).epsilon(0.2));
    CHECK(Far == Catch::Approx(ExpectedWidth(2.0)).epsilon(0.2));
    Stage.ShutdownCleanly();
}

TEST_CASE("A blocked panel leaves neither its colour nor its highlight", "[render][shadow][lights]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping overlapping panel shadow test");
    }
    const char* const Floor = GENERATE(PlainMaterial, GlossyMaterial);
    // The red panel is mirrored into the camera and has a plate in its way; the blue one lights the floor from the
    // side.
    render::RenderScene Blocked = MakePanelScene();
    Blocked.Objects.front().MaterialOverridePath = core::StringId::FromText(Floor);
    Blocked.LocalLights = {
        MakePanel({6.0f, 4.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 0.0f, 12.0f}),
        MakePanel({0.0f, 4.0f, 0.0f}, {0.3f, 0.3f}, {12.0f, 0.0f, 0.0f}),
    };
    Blocked.Objects.push_back(MakePlate({0.0f, 3.0f, 0.0f}, {2.0f, 0.02f, 2.0f}, PlainMaterial));
    render::RenderScene Alone = Blocked;
    Alone.LocalLights.pop_back();
    render::RenderScene Open = Blocked;
    Open.Objects.pop_back();

    const render::ImageRgba8 AloneImage = Stage.Draw(Alone);
    const double FromBlocked = test::MeanAbsoluteDifference(Stage.Draw(Blocked), AloneImage);
    const double FromOpen = test::MeanAbsoluteDifference(Stage.Draw(Open), AloneImage);
    INFO("floor " << Floor << ", difference blocked " << FromBlocked << ", open " << FromOpen);
    CHECK(FromOpen > 10.0 * FromBlocked);
    CHECK(FromBlocked * 255.0 < 0.5);
    Stage.ShutdownCleanly();
}

TEST_CASE(
    "Panel shadows leave out what is cut away, what casts none and the light's own source",
    "[render][shadow][lights]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping panel shadow caster test");
    }
    const bool RayTraced = GENERATE(true, false);
    const auto ShadeUnder = [&](const render::RenderObject& Caster, f32 SourceAreaM2) {
        render::RenderScene Scene = MakePanelScene();
        Scene.PostProcess.RayTracedShadows = RayTraced;
        Scene.LocalLights.front().SourceAreaM2 = SourceAreaM2;
        Scene.Objects.push_back(Caster);
        return ShadeOverLit(Stage.DrawColumns(Scene));
    };
    render::RenderObject Unshadowed = MakeCaster(2.0f);
    Unshadowed.CastShadows = false;
    render::RenderObject Glowing = MakeCaster(2.0f);
    Glowing.SourceOfLight = 0u;
    INFO("ray traced " << RayTraced);
    CHECK(ShadeUnder(MakeCaster(2.0f), 0.0f) < 0.1);
    CHECK(ShadeUnder(MakeCaster(2.0f, CutAwayMaterial), 0.0f) > 0.98);
    CHECK(ShadeUnder(Unshadowed, 0.0f) > 0.98);
    CHECK(ShadeUnder(Glowing, 1.0f) > 0.98);
    CHECK(ShadeUnder(Glowing, 0.0f) < 0.1);
    Stage.ShutdownCleanly();
}

TEST_CASE("Without rays or TAA a panel's shadow comes from its shadow map", "[render][shadow][lights]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ShadowStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping panel shadow fallback test");
    }
    const auto CheckShadow = [&](render::AntiAliasingMode AntiAliasing, bool RayTraced, bool ExpectsRays) {
        render::RenderScene Scene = MakePanelScene();
        Scene.PostProcess.AntiAliasing = AntiAliasing;
        Scene.PostProcess.RayTracedShadows = RayTraced;
        Scene.Objects.push_back(MakeCaster(2.0f));
        CHECK(ShadeOverLit(Stage.DrawColumns(Scene)) < 0.1);
        CHECK(test::GraphHasPass(Stage.TargetRenderer, "RectLightVisibilityTracePass") == ExpectsRays);
    };
    CheckShadow(render::AntiAliasingMode::Taa, true, Stage.SupportsRayQuery());
    CheckShadow(render::AntiAliasingMode::Taa, false, false);
    CheckShadow(render::AntiAliasingMode::Fxaa, true, false);
    Stage.ShutdownCleanly();
}
