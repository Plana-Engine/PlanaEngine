#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Volumetric fog (froxels + height fog) and ray-marched spot beams on the volumetric_beams scene.

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::MakeGpuSceneConfig("plana-volumetrics", PLANA_TEST_SCENE_DIR "/volumetric_beams.scene.json");
}

// Fog values these tests switch between (the scenes' fog presets; "" = no Fog component, no fog).
[[nodiscard]] const core::Json& FogPresets() {
    static const core::Json Presets = plana::test::ParseJsonText(R"({
  "light_haze": {
    "ambient_radiance": [
      0.01,
      0.012,
      0.018
    ],
    "anisotropy": 0.35,
    "fog_density": 0.012,
    "fog_enabled": true,
    "froxel_slices": 96,
    "froxel_tile_size_pixels": 8,
    "height_fog_base_y": 0.0,
    "height_fog_density": 0.025,
    "height_fog_falloff": 0.5,
    "local_light_scatter_scale": 3.0,
    "max_distance_m": 60.0,
    "spot_beams_enabled": false,
    "sun_scatter_scale": 1.0,
    "temporal_blend": 0.85
  },
  "stage_haze": {
    "ambient_radiance": [
      0.01,
      0.012,
      0.018
    ],
    "anisotropy": 0.35,
    "fog_density": 0.05,
    "fog_enabled": true,
    "froxel_slices": 96,
    "froxel_tile_size_pixels": 8,
    "height_fog_base_y": 0.0,
    "height_fog_density": 0.05,
    "height_fog_falloff": 0.4,
    "local_light_scatter_scale": 3.0,
    "max_distance_m": 40.0,
    "spot_beams_enabled": false,
    "sun_scatter_scale": 1.0,
    "temporal_blend": 0.85
  },
  "stage_haze_beams": {
    "ambient_radiance": [
      0.01,
      0.012,
      0.018
    ],
    "anisotropy": 0.35,
    "beam_max_lights": 16,
    "beam_method": "Raymarch",
    "beam_steps": 24,
    "fog_density": 0.05,
    "fog_enabled": true,
    "froxel_slices": 64,
    "froxel_tile_size_pixels": 16,
    "height_fog_base_y": 0.0,
    "height_fog_density": 0.05,
    "height_fog_falloff": 0.4,
    "local_light_scatter_scale": 3.0,
    "max_distance_m": 40.0,
    "spot_beams_enabled": true,
    "sun_scatter_scale": 1.0,
    "temporal_blend": 0.85
  },
  "stage_haze_beams_analytic": {
    "ambient_radiance": [
      0.01,
      0.012,
      0.018
    ],
    "anisotropy": 0.35,
    "beam_max_lights": 16,
    "beam_method": "Analytic",
    "beam_steps": 24,
    "fog_density": 0.05,
    "fog_enabled": true,
    "froxel_slices": 64,
    "froxel_tile_size_pixels": 16,
    "height_fog_base_y": 0.0,
    "height_fog_density": 0.05,
    "height_fog_falloff": 0.4,
    "local_light_scatter_scale": 3.0,
    "max_distance_m": 40.0,
    "spot_beams_enabled": true,
    "sun_scatter_scale": 1.0,
    "temporal_blend": 0.85
  },
  "stage_show": {
    "ambient_radiance": [
      0.008,
      0.01,
      0.016
    ],
    "anisotropy": 0.4,
    "beam_max_lights": 8,
    "beam_method": "Analytic",
    "beam_steps": 24,
    "fog_density": 0.035,
    "fog_enabled": true,
    "froxel_slices": 96,
    "froxel_tile_size_pixels": 8,
    "height_fog_base_y": 0.0,
    "height_fog_density": 0.04,
    "height_fog_falloff": 0.35,
    "local_light_scatter_scale": 2.0,
    "max_distance_m": 40.0,
    "spot_beams_enabled": true,
    "sun_scatter_scale": 1.0,
    "temporal_blend": 0.85
  },
  "street_night_beams": {
    "ambient_radiance": [
      0.0005,
      0.0006,
      0.001
    ],
    "anisotropy": 0.4,
    "beam_max_lights": 8,
    "beam_method": "Analytic",
    "beam_steps": 24,
    "fog_density": 0.02,
    "fog_enabled": true,
    "froxel_slices": 96,
    "froxel_tile_size_pixels": 8,
    "height_fog_base_y": 0.0,
    "height_fog_density": 0.02,
    "height_fog_falloff": 0.35,
    "local_light_scatter_scale": 2.0,
    "max_distance_m": 40.0,
    "spot_beams_enabled": true,
    "sun_scatter_scale": 0.05,
    "temporal_blend": 0.85
  }
})");
    return Presets;
}

void SetFogProfile(runtime::Runtime& Engine, std::string_view Profile) {
    world::World& World = Engine.GetWorld();
    std::vector<world::EntityId> Environments;
    World.Each<world::EnvironmentComponent>([&](world::EntityId Entity, const world::EnvironmentComponent&) {
        Environments.push_back(Entity);
    });
    for (const world::EntityId Entity : Environments) {
        if (Profile.empty()) {
            (void)World.Remove<render_extract::FogComponent>(Entity);
            continue;
        }
        REQUIRE(FogPresets().Contains(Profile));
        World.AddOrReplace<render_extract::FogComponent>(Entity);
        REQUIRE(World.ApplyEntityComponentsJson(Entity, core::Json{{"Fog", FogPresets()[Profile]}}));
    }
}

// Beam region: the air column under the overhead spot (x 0 m, y 1.5..3 m) against the night sky.
struct Regions {
    double Beam = 0.0;
    double Outside = 0.0;
};

[[nodiscard]] Regions Measure(const render::ImageRgba8& Image) {
    return Regions{
        .Beam = plana::test::MeanLuma(Image, 152, 35, 168, 80),
        .Outside = plana::test::MeanLuma(Image, 40, 35, 80, 80),
    };
}

// Mean absolute 4-neighbor Laplacian of luma (0..1) over a pixel rectangle: the per-pixel speckle a dithered
// beam leaves after TAA. Smooth gradients and soft shadow edges contribute little.
[[nodiscard]] double HighFrequencyNoise(const render::ImageRgba8& Image, u32 X0, u32 Y0, u32 X1, u32 Y1) {
    const auto Luma = [&](u32 X, u32 Y) {
        const usize Index = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
        return ((0.2126 * Image.Pixels[Index]) + (0.7152 * Image.Pixels[Index + 1u]) +
                (0.0722 * Image.Pixels[Index + 2u])) /
            255.0;
    };
    double Sum = 0.0;
    u64 Count = 0;
    for (u32 Y = std::max(Y0, 1u); Y + 1u < std::min(Y1, Image.Height); ++Y) {
        for (u32 X = std::max(X0, 1u); X + 1u < std::min(X1, Image.Width); ++X) {
            Sum += std::abs((4.0 * Luma(X, Y)) - Luma(X - 1u, Y) - Luma(X + 1u, Y) - Luma(X, Y - 1u) - Luma(X, Y + 1u));
            ++Count;
        }
    }
    return (Count > 0u) ? (Sum / static_cast<double>(Count)) : 0.0;
}

// Light step harness. Holds the camera still, lets the fog history settle, multiplies every spot light's
// intensity by IntensityScale between two rendered frames, and records the beam-region luma of each rendered frame
// after the step. R2 (fog history clamp) asserts FramesTo95Percent <= 2.
struct LightStepResponse {
    double Before = 0.0;
    double After = 0.0;
    std::vector<double> Series;
    // First frame after the step whose luma covers 95% of the Before -> After change (Series.size() if never).
    usize FramesTo95Percent = 0;
};

[[nodiscard]] LightStepResponse MeasureLightStep(
    runtime::Runtime& Engine,
    f32 IntensityScale,
    u32 SettleFrames,
    u32 ResponseFrames
) {
    // Each offscreen capture renders one frame without stepping the simulation, so the fog history advances one
    // frame per capture while every other input stays fixed.
    render::ImageRgba8 Image{};
    for (u32 Frame = 0; Frame < SettleFrames; ++Frame) {
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
    }
    LightStepResponse Response{};
    Response.Before = Measure(Image).Beam;
    Engine.GetWorld().Each<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Spot) {
        Spot.IntensityLm *= IntensityScale;
    });
    for (u32 Frame = 0; Frame < ResponseFrames; ++Frame) {
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        Response.Series.push_back(Measure(Image).Beam);
    }
    Response.After = Response.Series.back();
    const double Target = 0.95 * std::abs(Response.After - Response.Before);
    const auto Reached = std::ranges::find_if(Response.Series, [&](double Luma) {
        return std::abs(Luma - Response.Before) >= Target;
    });
    Response.FramesTo95Percent = static_cast<usize>(Reached - Response.Series.begin()) + 1u;
    return Response;
}

}  // namespace

TEST_CASE("The Fog component refuses out-of-range fog values", "[render][runtime][volumetrics]") {
    render_extract::FogComponent Params{};

    render::RenderVolumetricSettings Settings{};
    Params.ApplyTo(Settings);
    CHECK_FALSE(Settings.Enabled);
    Params.FogEnabled = true;
    Params.FogDensity = 0.05f;
    Params.ApplyTo(Settings);
    CHECK(Settings.Enabled);
    CHECK(Settings.BeamMethod == render::SpotBeamMethod::Analytic);
    CHECK(Settings.BeamMaxLights == 8u);
    Params.BeamMethod = render::SpotBeamMethod::Raymarch;
    Params.ApplyTo(Settings);
    CHECK(Settings.BeamMethod == render::SpotBeamMethod::Raymarch);

    // Out-of-range values are refused when written (the field ranges), whoever writes them.
    const core::TypeDescriptor& Descriptor = render_extract::FogComponent::DescribeType();
    for (const core::Json& BadPatch : {
             core::Json{{"froxel_slices", 4}},
             core::Json{{"anisotropy", 0.99}},
             core::Json{{"temporal_blend", 1.0}},
         }) {
        render_extract::FogComponent Bad = Params;
        CHECK_FALSE(Descriptor.PatchFromJson(&Bad, BadPatch));
    }
}

TEST_CASE("Volumetrics: haze shows spot beams and leaves the dark sky dark", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping volumetrics test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // Hybrid: froxel haze + ray-marched beam (the scene's profile).
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 1u);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels > 0u);
    const core::Json VolumeJson = TargetRenderer->Inspect()["volumetrics"];
    CHECK(VolumeJson["enabled"].AsBool().value_or(false));
    CHECK(VolumeJson["temporal_history"].AsBool().value_or(false));
    render::ImageRgba8 Hybrid{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Hybrid, true));

    // Froxels only.
    SetFogProfile(Engine, "stage_haze");
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 0u);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels > 0u);
    render::ImageRgba8 FroxelOnly{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(FroxelOnly, true));

    // No fog.
    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels == 0u);
    CHECK_FALSE(TargetRenderer->Inspect()["volumetrics"]["enabled"].AsBool().value_or(false));
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));

    const Regions HybridLuma = Measure(Hybrid);
    const Regions FroxelLuma = Measure(FroxelOnly);
    const Regions ClearLuma = Measure(Clear);
    INFO("beam luma hybrid=" << HybridLuma.Beam << " froxel=" << FroxelLuma.Beam << " clear=" << ClearLuma.Beam);
    INFO(
        "outside luma hybrid=" << HybridLuma.Outside << " froxel=" << FroxelLuma.Outside
                               << " clear=" << ClearLuma.Outside
    );
    CHECK(HybridLuma.Beam > ClearLuma.Beam + 0.05);
    CHECK(FroxelLuma.Beam > ClearLuma.Beam + 0.03);
    // Away from the beam the haze only carries the faint ambient / moonlight term.
    CHECK(HybridLuma.Outside < HybridLuma.Beam * 0.6);
    CHECK(FroxelLuma.Outside < FroxelLuma.Beam * 0.6);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("Street night haze shows spot beams with a thinner veil than stage_show", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping street night haze test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));

    const auto Capture = [&](const std::string& Profile) {
        SetFogProfile(Engine, Profile);
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Measure(Image);
    };
    const Regions Street = Capture("street_night_beams");
    const Regions Show = Capture("stage_show");
    const Regions Clear = Capture("");
    INFO("beam luma street=" << Street.Beam << " show=" << Show.Beam << " clear=" << Clear.Beam);
    INFO("outside luma street=" << Street.Outside << " show=" << Show.Outside << " clear=" << Clear.Outside);
    // The shaft still reads, while the air away from it stays darker than under the denser stage haze (an open
    // street has no backdrop to hide that veil).
    CHECK(Street.Beam > Clear.Beam + 0.03);
    CHECK(Street.Outside < Street.Beam * 0.6);
    CHECK(Street.Outside <= Show.Outside);

    Engine.Shutdown();
}

TEST_CASE("Volumetric beam golden image", "[render][volumetrics][golden]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping volumetric golden");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    test::CheckGoldenImage(
        "volumetric_beams_320x240.png",
        Captured,
        Engine.GetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer
    );

    Engine.Shutdown();
}

TEST_CASE("Volumetrics: fog follows a light step within two frames", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    struct StepCase {
        const char* Profile = "";
        f32 Scale = 1.0f;
    };
    // Froxels only isolate the temporal history; the hybrid profile adds the per-frame beam ray march on top.
    // Raising and lowering the light both show up, since history lag hurts a blackout as much as a flash.
    static constexpr std::array<StepCase, 3> Cases = {{
        {.Profile = "stage_haze", .Scale = 3.0f},
        {.Profile = "stage_haze", .Scale = 1.0f / 3.0f},
        {.Profile = "stage_haze_beams", .Scale = 3.0f},
    }};
    for (const StepCase& Case : Cases) {
        DYNAMIC_SECTION("Profile " << Case.Profile << " x" << Case.Scale) {
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeConfig())) {
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping light step harness");
            }
            // FXAA, the anti-aliasing this test was written for: TAA blends each frame with the ones before it.
            REQUIRE(
                Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}, {"auto_exposure_enabled", false}})
            );
            SetFogProfile(Engine, Case.Profile);
            REQUIRE(Engine.StepFrames(2) == 2ULL);

            const LightStepResponse Response = MeasureLightStep(Engine, Case.Scale, 40u, 60u);
            std::string SeriesText;
            for (const double Luma : Response.Series) {
                SeriesText += std::to_string(Luma).substr(0, 6) + " ";
            }
            WARN(
                "Light step " << Case.Profile << " x" << Case.Scale << ": beam luma " << Response.Before << " -> "
                              << Response.After << ", 95% after " << Response.FramesTo95Percent
                              << " frames. Series: " << SeriesText
            );
            // The step is visible and the history settles within the recorded window.
            CHECK(std::abs(Response.After - Response.Before) > 0.01);
            CHECK(Response.FramesTo95Percent < Response.Series.size());
            // The clamped history reaches 95% of the new lighting within two frames.
            CHECK(Response.FramesTo95Percent <= 2u);

            Engine.Shutdown();
        }
    }
}

namespace {

// Moves every camera; with Cut set, marks the move as a hard cut (CameraComponent::MarkCut).
void PlaceCamera(runtime::Runtime& Engine, const core::WorldPosition64& Position, bool Cut) {
    Engine.GetWorld().Each<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId, world::TransformComponent& Transform, world::CameraComponent& Camera) {
            Transform.Position = Position;
            if (Cut) {
                Camera.MarkCut();
            }
        }
    );
}

// Largest per-channel difference (0..255, alpha ignored) of two captures of the same size.
[[nodiscard]] u32 MaxChannelDifference(const render::ImageRgba8& A, const render::ImageRgba8& B) {
    REQUIRE(A.Pixels.size() == B.Pixels.size());
    u32 Largest = 0u;
    for (usize Index = 0; Index < A.Pixels.size(); ++Index) {
        if ((Index % 4u) == 3u) {
            continue;
        }
        Largest = std::max(
            Largest,
            static_cast<u32>(std::abs(static_cast<i32>(A.Pixels[Index]) - static_cast<i32>(B.Pixels[Index])))
        );
    }
    return Largest;
}

}  // namespace

TEST_CASE("Camera cut: the frame after a cut does not depend on the view before it", "[render][volumetrics][camera]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const core::WorldPosition64 StartView{0.0, 2.6, -7.2};
    const core::WorldPosition64 CutView{-2.4, 1.7, -5.2};

    // Renders HistoryFrames frames from HistoryView (TAA, froxel fog history and auto exposure all accumulate),
    // moves to CutView (a hard cut when Cut is set) and captures the next frame.
    const auto RenderAfter = [&](const core::WorldPosition64& HistoryView,
                                 bool Cut,
                                 render::ImageRgba8& OutImage,
                                 u64& OutCuts) {
        runtime::Runtime Engine;
        if (!Engine.Initialize(MakeConfig())) {
            return false;
        }
        REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Taa"}, {"auto_exposure_enabled", true}}));
        SetFogProfile(Engine, "stage_haze");
        PlaceCamera(Engine, HistoryView, false);
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        for (u32 Frame = 0; Frame < 20u; ++Frame) {
            REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        }
        PlaceCamera(Engine, CutView, Cut);
        REQUIRE(Engine.RenderAndCaptureOffscreen(OutImage, true));
        const render::Renderer* TargetRenderer = Engine.GetRenderer();
        REQUIRE(TargetRenderer != nullptr);
        OutCuts = TargetRenderer->Inspect()["camera_cuts"].AsU64().value_or(0);
        Engine.Shutdown();
        return true;
    };

    render::ImageRgba8 CutFromElsewhere{};
    u64 Cuts = 0;
    if (!RenderAfter(StartView, true, CutFromElsewhere, Cuts)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping camera cut test");
    }
    CHECK(Cuts == 1u);

    // Reference: the same cut taken while already standing at CutView, so no other view is in any history.
    render::ImageRgba8 CutInPlace{};
    REQUIRE(RenderAfter(CutView, true, CutInPlace, Cuts));
    // Control: the same move without a cut blends the old view in through TAA / fog history / exposure.
    render::ImageRgba8 MovedWithoutCut{};
    REQUIRE(RenderAfter(StartView, false, MovedWithoutCut, Cuts));
    CHECK(Cuts == 0u);

    const double CutDiff = test::MeanAbsoluteDifference(CutFromElsewhere, CutInPlace);
    const double LagDiff = test::MeanAbsoluteDifference(MovedWithoutCut, CutInPlace);
    const u32 CutMaxDiff = MaxChannelDifference(CutFromElsewhere, CutInPlace);
    const u32 LagMaxDiff = MaxChannelDifference(MovedWithoutCut, CutInPlace);
    INFO("cut: mean " << CutDiff << " max " << CutMaxDiff << "; no cut: mean " << LagDiff << " max " << LagMaxDiff);
    CHECK(CutMaxDiff <= 2u);
    CHECK(LagDiff > 0.002);
    CHECK(LagDiff > CutDiff * 4.0);
}

TEST_CASE("Analytic beams cut a shadow shaft for shadow-casting spots", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping analytic beam shadow test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // A plate across the cone 0.9 m under the spot: its shadow shaft covers the beam region below it.
    world::World& World = Engine.GetWorld();
    const world::EntityId Plate = World.Spawn("BeamOccluder");
    auto& PlateTransform = World.AddOrReplace<world::TransformComponent>(Plate);
    PlateTransform.Position = core::WorldPosition64{0.0, 3.6, 0.0};
    PlateTransform.Scale = core::Vec3{0.8f, 0.05f, 0.8f};
    World.AddOrReplace<world::MeshComponent>(Plate).MeshAssetPath = core::MeshPath("engine://primitives/box");
    World.AddOrReplace<world::MaterialOverrideComponent>(Plate).MaterialAssetPath =
        core::MaterialPath("engine://materials/checker");

    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));
    const double ClearBeam = Measure(Clear).Beam;

    SetFogProfile(Engine, "stage_haze_beams_analytic");
    const auto CaptureBeam = [&](bool CastShadows) {
        World.Each<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Spot) {
            Spot.CastShadows = CastShadows;
        });
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 1u);
        CHECK((TargetRenderer->GetLastFrameStats().LocalShadowTiles > 0u) == CastShadows);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Measure(Image).Beam;
    };
    const double Unshadowed = CaptureBeam(false);
    const double Shadowed = CaptureBeam(true);
    INFO("beam luma clear " << ClearBeam << " unshadowed " << Unshadowed << " shadowed " << Shadowed);
    // Without the shadow tap the beam passes through the plate; with it most of the in-scatter below is gone.
    CHECK(Unshadowed > ClearBeam + 0.05);
    CHECK((Shadowed - ClearBeam) < 0.5 * (Unshadowed - ClearBeam));

    // Noise guard (the analytic shadow taps are dithered; the PC comparison caught IGN / R2 stripes the eye sees but
    // a mean does not): around the shaft, the settled analytic beam is no speckier than the ray march reference.
    const auto CaptureNoise = [&](const char* Profile) {
        SetFogProfile(Engine, Profile);
        REQUIRE(Engine.StepFrames(32) == 32ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return HighFrequencyNoise(Image, 120, 20, 200, 110);
    };
    const double AnalyticNoise = CaptureNoise("stage_haze_beams_analytic");
    const double RaymarchNoise = CaptureNoise("stage_haze_beams");
    WARN("shadowed beam noise: analytic " << AnalyticNoise << " raymarch " << RaymarchNoise);
    CHECK(AnalyticNoise <= (RaymarchNoise * 1.25) + 1.0e-3);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("Analytic beam shadow shafts are smooth without TAA history", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping beam shadow smoothness test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // A small block in the cone: its shadow shaft has edges across most of the beam region.
    world::World& World = Engine.GetWorld();
    const world::EntityId Block = World.Spawn("BeamOccluder");
    auto& BlockTransform = World.AddOrReplace<world::TransformComponent>(Block);
    BlockTransform.Position = core::WorldPosition64{0.0, 3.6, 0.0};
    BlockTransform.Scale = core::Vec3{0.25f, 0.05f, 0.25f};
    World.AddOrReplace<world::MeshComponent>(Block).MeshAssetPath = core::MeshPath("engine://primitives/box");
    World.AddOrReplace<world::MaterialOverrideComponent>(Block).MaterialAssetPath =
        core::MaterialPath("engine://materials/checker");
    World.Each<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Spot) {
        Spot.CastShadows = true;
    });

    // A moving performer gives TAA no history to average the shadow dither over, so measure the frames right after
    // the haze appears.
    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    SetFogProfile(Engine, "stage_haze_beams_analytic");
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    render::ImageRgba8 FirstFrame{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(FirstFrame, true));
    const double Noise = HighFrequencyNoise(FirstFrame, 120, 20, 200, 110);
    WARN("shadowed beam noise without TAA history: " << Noise);
    // One dithered tap per segment measured 0.013 here; four stratified taps 0.008.
    CHECK(Noise < 0.0105);

    Engine.Shutdown();
}

TEST_CASE("Analytic beams match the ray march reference", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping beam method test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Clear{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Clear, true));
    const double ClearBeam = Measure(Clear).Beam;

    struct MethodCase {
        const char* Profile = "";
        const char* Method = "";
    };
    static constexpr std::array<MethodCase, 2> Cases = {{
        {.Profile = "stage_haze_beams", .Method = "raymarch"},
        {.Profile = "stage_haze_beams_analytic", .Method = "analytic"},
    }};
    double RaymarchGain = 0.0;
    for (const MethodCase& Case : Cases) {
        SetFogProfile(Engine, Case.Profile);
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        const core::Json VolumeJson = TargetRenderer->Inspect()["volumetrics"];
        CHECK(*VolumeJson["beam_method"].AsString() == Case.Method);
        CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 1u);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        const Regions Luma = Measure(Image);
        const double Gain = Luma.Beam - ClearBeam;
        if (RaymarchGain == 0.0) {
            RaymarchGain = Gain;
        }
        INFO(
            Case.Method << ": beam " << Luma.Beam << " outside " << Luma.Outside << " clear " << ClearBeam
                        << " gain vs raymarch " << (Gain / std::max(RaymarchGain, 1e-6))
        );
        CHECK(Luma.Beam > ClearBeam + 0.05);
        CHECK(Luma.Outside < Luma.Beam * 0.6);
        // Same light, same medium: every method lands in the ray march's ballpark (they approximate the shadow and
        // the medium differently, so only gross errors fail).
        CHECK(Gain > RaymarchGain * 0.4);
        CHECK(Gain < RaymarchGain * 2.5);
    }

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}
