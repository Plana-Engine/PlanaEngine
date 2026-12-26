#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdlib>
#include <limits>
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
#include "plana/core/Math.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::InTestGame(
        plana::test::MakeGpuSceneConfig("plana-volumetrics", "game://scenes/volumetric_beams.scene.json")
    );
}

[[nodiscard]] const core::Json& FogPresets() {
    static const core::Json Presets = plana::test::ParseJsonText(R"({
  "light_haze": {
    "fog_ambient_radiance_nits": [
      0.01,
      0.012,
      0.018
    ],
    "fog_anisotropy": 0.35,
    "fog_density_per_m": 0.012,
    "fog_enabled": true,
    "fog_froxel_slices": 96,
    "fog_froxel_tile_size_pixels": 8,
    "fog_base_height_m": 0.0,
    "fog_height_density_per_m": 0.025,
    "fog_height_falloff_per_m": 0.5,
    "fog_local_light_scatter_scale": 3.0,
    "fog_max_distance_m": 60.0,
    "fog_spot_beams_enabled": false,
    "fog_sun_scatter_scale": 1.0,
    "fog_temporal_blend": 0.85
  },
  "stage_haze": {
    "fog_ambient_radiance_nits": [
      0.01,
      0.012,
      0.018
    ],
    "fog_anisotropy": 0.35,
    "fog_density_per_m": 0.05,
    "fog_enabled": true,
    "fog_froxel_slices": 96,
    "fog_froxel_tile_size_pixels": 8,
    "fog_base_height_m": 0.0,
    "fog_height_density_per_m": 0.05,
    "fog_height_falloff_per_m": 0.4,
    "fog_local_light_scatter_scale": 3.0,
    "fog_max_distance_m": 40.0,
    "fog_spot_beams_enabled": false,
    "fog_sun_scatter_scale": 1.0,
    "fog_temporal_blend": 0.85
  },
  "stage_haze_beams": {
    "fog_ambient_radiance_nits": [
      0.01,
      0.012,
      0.018
    ],
    "fog_anisotropy": 0.35,
    "fog_beam_max_lights": 16,
    "fog_beam_method": "Raymarch",
    "fog_beam_steps": 24,
    "fog_density_per_m": 0.05,
    "fog_enabled": true,
    "fog_froxel_slices": 64,
    "fog_froxel_tile_size_pixels": 16,
    "fog_base_height_m": 0.0,
    "fog_height_density_per_m": 0.05,
    "fog_height_falloff_per_m": 0.4,
    "fog_local_light_scatter_scale": 3.0,
    "fog_max_distance_m": 40.0,
    "fog_spot_beams_enabled": true,
    "fog_sun_scatter_scale": 1.0,
    "fog_temporal_blend": 0.85
  },
  "stage_haze_beams_analytic": {
    "fog_ambient_radiance_nits": [
      0.01,
      0.012,
      0.018
    ],
    "fog_anisotropy": 0.35,
    "fog_beam_max_lights": 16,
    "fog_beam_method": "Analytic",
    "fog_beam_steps": 24,
    "fog_density_per_m": 0.05,
    "fog_enabled": true,
    "fog_froxel_slices": 64,
    "fog_froxel_tile_size_pixels": 16,
    "fog_base_height_m": 0.0,
    "fog_height_density_per_m": 0.05,
    "fog_height_falloff_per_m": 0.4,
    "fog_local_light_scatter_scale": 3.0,
    "fog_max_distance_m": 40.0,
    "fog_spot_beams_enabled": true,
    "fog_sun_scatter_scale": 1.0,
    "fog_temporal_blend": 0.85
  },
  "stage_show": {
    "fog_ambient_radiance_nits": [
      0.008,
      0.01,
      0.016
    ],
    "fog_anisotropy": 0.4,
    "fog_beam_max_lights": 8,
    "fog_beam_method": "Analytic",
    "fog_beam_steps": 24,
    "fog_density_per_m": 0.035,
    "fog_enabled": true,
    "fog_froxel_slices": 96,
    "fog_froxel_tile_size_pixels": 8,
    "fog_base_height_m": 0.0,
    "fog_height_density_per_m": 0.04,
    "fog_height_falloff_per_m": 0.35,
    "fog_local_light_scatter_scale": 2.0,
    "fog_max_distance_m": 40.0,
    "fog_spot_beams_enabled": true,
    "fog_sun_scatter_scale": 1.0,
    "fog_temporal_blend": 0.85
  },
  "street_night_beams": {
    "fog_ambient_radiance_nits": [
      0.0005,
      0.0006,
      0.001
    ],
    "fog_anisotropy": 0.4,
    "fog_beam_max_lights": 8,
    "fog_beam_method": "Analytic",
    "fog_beam_steps": 24,
    "fog_density_per_m": 0.02,
    "fog_enabled": true,
    "fog_froxel_slices": 96,
    "fog_froxel_tile_size_pixels": 8,
    "fog_base_height_m": 0.0,
    "fog_height_density_per_m": 0.02,
    "fog_height_falloff_per_m": 0.35,
    "fog_local_light_scatter_scale": 2.0,
    "fog_max_distance_m": 40.0,
    "fog_spot_beams_enabled": true,
    "fog_sun_scatter_scale": 0.05,
    "fog_temporal_blend": 0.85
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
            World.Remove<render_extract::FogComponent>(Entity);
            continue;
        }
        REQUIRE(FogPresets().Contains(Profile));
        World.AddOrReplace<render_extract::FogComponent>(Entity);
        REQUIRE(
            World.ApplyEntityComponentsJson(Entity, core::Json{{"Fog", FogPresets()[Profile]}}, core::FieldFilter::All)
        );
    }
}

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

struct LightStepResponse {
    double Before = 0.0;
    double After = 0.0;
    std::vector<double> Series;
    usize FramesTo95Percent = 0;
};

[[nodiscard]] LightStepResponse MeasureLightStep(
    runtime::Runtime& Engine,
    f32 IntensityScale,
    u32 SettleFrames,
    u32 ResponseFrames
) {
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

    CHECK_FALSE(Params.ToRenderSettings().Enabled);
    Params.Fog.Enabled = true;
    CHECK_FALSE(Params.ToRenderSettings().Enabled);
    Params.Fog.DensityPerM = 0.05f;
    CHECK(Params.ToRenderSettings().Enabled);
    CHECK(Params.ToRenderSettings().BeamMethod == render::SpotBeamMethod::Analytic);
    CHECK(Params.ToRenderSettings().BeamMaxLights == 8u);
    Params.Fog.BeamMethod = render::SpotBeamMethod::Raymarch;
    CHECK(Params.ToRenderSettings().BeamMethod == render::SpotBeamMethod::Raymarch);

    const core::TypeDescriptor& Descriptor = render_extract::FogComponent::DescribeType();
    for (const core::Json& BadPatch : {
             core::Json{{"fog_froxel_slices", 4}},
             core::Json{{"fog_anisotropy", 0.99}},
             core::Json{{"fog_temporal_blend", 1.0}},
         }) {
        render_extract::FogComponent Bad = Params;
        CHECK_FALSE(Descriptor.PatchFromJson(&Bad, BadPatch, core::FieldFilter::All));
    }
}

TEST_CASE("Volumetrics: haze shows spot beams and leaves the dark sky dark", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping volumetrics test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 1u);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels > 0u);
    const core::Json VolumeJson = TargetRenderer->Inspect()["volumetrics"];
    CHECK(VolumeJson["enabled"] == true);
    CHECK(VolumeJson["temporal_history"] == true);
    render::ImageRgba8 Hybrid{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Hybrid, true));

    SetFogProfile(Engine, "stage_haze");
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricBeams == 0u);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels > 0u);
    render::ImageRgba8 FroxelOnly{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(FroxelOnly, true));

    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(TargetRenderer->GetLastFrameStats().VolumetricFroxels == 0u);
    CHECK(TargetRenderer->Inspect()["volumetrics"]["enabled"] == false);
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
    CHECK(Street.Beam > Clear.Beam + 0.03);
    CHECK(Street.Outside < Street.Beam * 0.6);
    CHECK(Street.Outside <= Show.Outside);

    Engine.Shutdown();
}

TEST_CASE("The default fog slices look like five times as many slices", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping fog slice test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    const auto SettledPixels = [&](u32 Slices) {
        SetFogProfile(Engine, "stage_haze");
        Engine.GetWorld().Each<render_extract::FogComponent>([&](world::EntityId, render_extract::FogComponent& Fog) {
            Fog.Fog.FroxelSlices = Slices;
        });
        REQUIRE(Engine.StepFrames(60) == 60ULL);
        std::vector<double> Mean;
        for (u32 Frame = 0; Frame < 16u; ++Frame) {
            render::ImageRgba8 Image{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
            Mean.resize(Image.Pixels.size());
            for (usize Index = 0; Index < Mean.size(); ++Index) {
                Mean[Index] += static_cast<double>(Image.Pixels[Index]) / 16.0;
            }
        }
        return Mean;
    };
    const std::vector<double> Fine = SettledPixels(240u);
    const std::vector<double> Default = SettledPixels(render::RenderVolumetricSettings{}.FroxelSlices);
    REQUIRE(Fine.size() == Default.size());
    double SquaredError = 0.0;
    for (usize Index = 0; Index < Fine.size(); ++Index) {
        SquaredError += (Default[Index] - Fine[Index]) * (Default[Index] - Fine[Index]);
    }
    const double Rmse = std::sqrt(SquaredError / static_cast<double>(Fine.size()));
    INFO("rmse against 240 slices, of 255: " << Rmse);
    CHECK(Rmse < 2.0);

    Engine.Shutdown();
}

TEST_CASE("Volumetrics: fog follows a light step within two frames", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    struct StepCase {
        const char* Profile = "";
        f32 Scale = 1.0f;
    };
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
            CHECK(std::abs(Response.After - Response.Before) > 0.01);
            CHECK(Response.FramesTo95Percent < Response.Series.size());
            CHECK(Response.FramesTo95Percent <= 2u);

            Engine.Shutdown();
        }
    }
}

namespace {

void PlaceCamera(runtime::Runtime& Engine, const core::WorldPosition64& Position, bool Cut) {
    Engine.GetWorld().Each<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId Entity, world::TransformComponent Transform, world::CameraComponent& Camera) {
            Transform.Position = Position;
            Engine.GetWorld().Set(Entity, Transform);
            if (Cut) {
                Camera.MarkCut();
            }
        }
    );
}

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
        const render::Renderer* TargetRenderer = Engine.TryGetRenderer();
        REQUIRE(TargetRenderer != nullptr);
        OutCuts = TargetRenderer->Inspect()["camera_cuts"].AsU64().value_or(std::numeric_limits<u64>::max());
        Engine.Shutdown();
        return true;
    };

    render::ImageRgba8 CutFromElsewhere{};
    u64 Cuts = 0;
    if (!RenderAfter(StartView, true, CutFromElsewhere, Cuts)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping camera cut test");
    }
    CHECK(Cuts == 1u);

    render::ImageRgba8 CutInPlace{};
    REQUIRE(RenderAfter(CutView, true, CutInPlace, Cuts));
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
    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    world::World& World = Engine.GetWorld();
    const world::EntityId Plate = World.Spawn("BeamOccluder");
    world::TransformComponent PlateTransform{};
    PlateTransform.Position = core::WorldPosition64{0.0, 3.6, 0.0};
    PlateTransform.Scale = core::Vec3{0.8f, 0.05f, 0.8f};
    World.AddOrReplace<world::TransformComponent>(Plate, PlateTransform);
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
    CHECK(Unshadowed > ClearBeam + 0.05);
    CHECK((Shadowed - ClearBeam) < 0.5 * (Unshadowed - ClearBeam));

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
    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    world::World& World = Engine.GetWorld();
    const world::EntityId Block = World.Spawn("BeamOccluder");
    world::TransformComponent BlockTransform{};
    BlockTransform.Position = core::WorldPosition64{0.0, 3.6, 0.0};
    BlockTransform.Scale = core::Vec3{0.25f, 0.05f, 0.25f};
    World.AddOrReplace<world::TransformComponent>(Block, BlockTransform);
    World.AddOrReplace<world::MeshComponent>(Block).MeshAssetPath = core::MeshPath("engine://primitives/box");
    World.AddOrReplace<world::MaterialOverrideComponent>(Block).MaterialAssetPath =
        core::MaterialPath("engine://materials/checker");
    World.Each<world::SpotLightComponent>([&](world::EntityId, world::SpotLightComponent& Spot) {
        Spot.CastShadows = true;
    });

    SetFogProfile(Engine, "");
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    SetFogProfile(Engine, "stage_haze_beams_analytic");
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    render::ImageRgba8 FirstFrame{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(FirstFrame, true));
    const double Noise = HighFrequencyNoise(FirstFrame, 120, 20, 200, 110);
    WARN("shadowed beam noise without TAA history: " << Noise);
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
    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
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
        CHECK(Gain > RaymarchGain * 0.4);
        CHECK(Gain < RaymarchGain * 2.5);
    }

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE("Fog in front of an object does not depend on where the camera looks", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 180;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping fog distance test");
    }
    constexpr f32 DensityPerM = 0.05f;
    constexpr f32 DistanceM = 14.0f;
    const auto BrightestOfBall = [&](f32 YawDeg, bool FogEnabled, f32 Radiance) {
        render::RenderScene Scene{};
        const f32 Yaw = glm::radians(YawDeg);
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
        Scene.Camera.Forward = core::Vec3{std::sin(Yaw), 0.0f, -std::cos(Yaw)};
        Scene.Camera.AspectRatio = 320.0f / 180.0f;
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
        Scene.PostProcess.AutoExposureEnabled = false;
        Scene.PostProcess.Bloom.Enabled = false;
        Scene.Environment.SunIntensity = 0.0f;
        Scene.Environment.SkyIntensity = 0.0f;
        Scene.Environment.SkyZenithColor = core::Vec3{0.0f};
        Scene.Environment.SkyHorizonColor = core::Vec3{0.0f};
        Scene.Environment.GroundColor = core::Vec3{0.0f};
        render::RenderObject Ball{};
        Ball.MeshKind = render::RenderMeshKind::Sphere;
        Ball.UseBindlessChecker = false;
        Ball.ShadingOverride = render::RenderShadingModelOverride::Unlit;
        Ball.WorldPosition = core::WorldPosition64{0.0, 0.0, -static_cast<f64>(DistanceM) - 1.0};
        Ball.Scale = core::Vec3{2.0f};
        Ball.TintColor = core::Vec4{Radiance, Radiance, Radiance, 1.0f};
        Scene.Objects.push_back(Ball);
        Scene.Volumetrics.Enabled = FogEnabled;
        Scene.Volumetrics.DensityPerM = DensityPerM;
        Scene.Volumetrics.SunScatterScale = 0.0f;
        Scene.Volumetrics.LocalLightScatterScale = 0.0f;
        Scene.Volumetrics.TemporalBlend = 0.0f;
        TargetRenderer.SetRenderScene(std::move(Scene));
        for (u32 Frame = 0; Frame < 2u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        plana::test::SaveTestImage(
            "fog_ball_" + std::string(FogEnabled ? "fog_" : "clear_") + std::to_string(static_cast<i32>(YawDeg)),
            Image
        );
        i32 Brightest = 0;
        for (usize Index = 0; Index < Image.Pixels.size(); Index += 4u) {
            Brightest = std::max(Brightest, static_cast<i32>(Image.Pixels[Index + 1u]));
        }
        return Brightest;
    };
    // Without fog, a ball that is as dark as the fog should make it.
    const i32 Expected = BrightestOfBall(40.0f, false, std::exp(-DensityPerM * DistanceM));
    const i32 InTheMiddle = BrightestOfBall(0.0f, true, 1.0f);
    const i32 AtTheEdge = BrightestOfBall(40.0f, true, 1.0f);
    INFO("expected " << Expected << ", in the middle " << InTheMiddle << ", at the edge " << AtTheEdge);
    CHECK(std::abs(InTheMiddle - Expected) <= 3);
    CHECK(std::abs(AtTheEdge - Expected) <= 3);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("The glow of a lamp in fog does not flicker", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 960;
    Config.Height = 540;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping fog flicker test");
    }
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 180.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.SkyIntensity = 0.0f;
    Scene.Environment.SkyZenithColor = core::Vec3{0.0f};
    Scene.Environment.SkyHorizonColor = core::Vec3{0.0f};
    Scene.Environment.GroundColor = core::Vec3{0.0f};
    render::RenderLocalLight Lamp{};
    Lamp.WorldPosition = core::WorldPosition64{0.0, 0.0, -12.0};
    Lamp.Intensity = 2.0f;
    Lamp.RangeM = 16.0f;
    Scene.LocalLights.push_back(Lamp);
    Scene.Volumetrics.Enabled = true;
    Scene.Volumetrics.DensityPerM = 0.02f;
    // As fine as eight pixels at 1080p: the lamp then shines in far fewer froxels.
    Scene.Volumetrics.FroxelTileSizePixels = 4;

    double Least = std::numeric_limits<double>::max();
    double Most = 0.0;
    // The fog moves its samples in a circle of 16 frames.
    for (u32 Frame = 0; Frame < 48u; ++Frame) {
        TargetRenderer.SetRenderScene(render::RenderScene{Scene});
        REQUIRE(TargetRenderer.RenderFrame(true));
        if (Frame < 32u) {
            continue;
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        const double Glow = plana::test::MeanLuma(Image, 472, 272, 488, 288);
        Least = std::min(Least, Glow);
        Most = std::max(Most, Glow);
    }
    INFO("glow from " << Least << " to " << Most);
    CHECK(Least > 0.05);
    CHECK(Most < 0.95);
    CHECK(Most < Least * 1.15);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("Evenly lit fog has no bright spots", "[render][volumetrics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 960;
    Config.Height = 540;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping fog spot test");
    }
    render::RenderScene Scene{};
    Scene.Camera.AspectRatio = 960.0f / 540.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.Environment.SunIntensity = 0.5f;
    Scene.Environment.SkyIntensity = 0.0f;
    Scene.Environment.SkyZenithColor = core::Vec3{0.0f};
    Scene.Environment.SkyHorizonColor = core::Vec3{0.0f};
    Scene.Environment.GroundColor = core::Vec3{0.0f};
    Scene.Volumetrics.Enabled = true;
    Scene.Volumetrics.DensityPerM = 0.02f;
    // The more froxels, the closer to the camera the nearest of their samples comes.
    Scene.Volumetrics.FroxelTileSizePixels = 4;

    render::ImageRgba8 Previous{};
    i32 LargestStep = 0;
    // The fog moves its samples in a circle of 16 frames.
    for (u32 Frame = 0; Frame < 33u; ++Frame) {
        TargetRenderer.SetRenderScene(render::RenderScene{Scene});
        REQUIRE(TargetRenderer.RenderFrame(true));
        if (Frame < 16u) {
            continue;
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        for (usize Index = 0; Index < Previous.Pixels.size(); ++Index) {
            LargestStep = std::max(LargestStep, std::abs(Image.Pixels[Index] - Previous.Pixels[Index]));
        }
        Previous = std::move(Image);
    }
    const double Brightness = plana::test::MeanLuma(Previous, 0, 0, 960, 540);
    INFO("brightness " << Brightness << ", largest change of a pixel from one frame to the next " << LargestStep);
    CHECK(Brightness > 0.05);
    CHECK(LargestStep <= 8);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}
