// The fine quality values of the render tuning ("advanced_*", "tone_curve_*") change the picture of the running engine,
// and the defaults bring the first picture back.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct LiveValue {
    std::string_view ToneMapper;
    std::string Key;
    core::Json Changed;
    core::Json Default;
};

void SpawnLitScene(world::World& SimWorld) {
    const world::EntityId Camera = SimWorld.Spawn("Camera");
    SimWorld.AddOrReplace<world::TransformComponent>(Camera).Position = core::WorldPosition64{0.0, 1.5, 4.0};
    SimWorld.AddOrReplace<world::CameraComponent>(Camera).Order = 100;
    SimWorld.AddOrReplace<world::ProjectionComponent>(Camera);
    SimWorld.AddOrReplace<world::ExposureComponent>(Camera).Ev100 = 16.5f;

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Scale = core::Vec3{20.0f, 0.1f, 20.0f};
    SimWorld.AddOrReplace<world::MeshComponent>(Floor).MeshAssetPath = core::MeshPath{"engine://primitives/box"};
    const world::EntityId Ball = SimWorld.Spawn("Ball");
    SimWorld.AddOrReplace<world::TransformComponent>(Ball).Position = core::WorldPosition64{0.0, 0.7, 0.0};
    SimWorld.AddOrReplace<world::MeshComponent>(Ball).MeshAssetPath = core::MeshPath{"engine://primitives/sphere"};

    const world::EntityId Environment = SimWorld.Spawn("Environment");
    SimWorld.AddOrReplace<world::TransformComponent>(Environment);
    SimWorld.AddOrReplace<world::EnvironmentComponent>(Environment);
    const world::EntityId Sun = SimWorld.Spawn("Sun");
    SimWorld.AddOrReplace<world::TransformComponent>(Sun).Rotation =
        core::QuatFromPitchYawRollDeg({-35.0f, 60.0f, 0.0f});
    SimWorld.AddOrReplace<world::DirectionalLightComponent>(Sun).ContactShadowLengthM = 0.4f;
    const world::EntityId Spot = SimWorld.Spawn("Spot");
    auto& SpotTransform = SimWorld.AddOrReplace<world::TransformComponent>(Spot);
    SpotTransform.Position = core::WorldPosition64{2.0, 4.0, 0.0};
    SpotTransform.Rotation = core::QuatFromPitchYawRollDeg({-60.0f, 90.0f, 0.0f});
    auto& SpotLight = SimWorld.AddOrReplace<world::SpotLightComponent>(Spot);
    SpotLight.IntensityLm = 2000000.0f;
    SpotLight.OuterConeDeg = core::Degrees{35.0f};
    SpotLight.CastShadows = true;
}

}  // namespace

TEST_CASE("Advanced render tuning changes the picture live and its defaults bring the first one back", "[render]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(test::MakeGpuSceneConfig("plana-advanced-settings", ""))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping advanced render settings test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}, {"auto_exposure_enabled", false}}));
    SpawnLitScene(Engine.GetWorld());

    const auto CaptureWith = [&Engine](const core::Json& Patch) {
        REQUIRE(Engine.PatchTuning("render", Patch));
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };
    const std::vector<LiveValue> LiveValues{
        {"Neutral", "advanced_sun_shadow_filter_scale", 3.0, 1.25},
        {"Neutral", "advanced_local_shadow_filter_scale", 2.0, 1.0},
        {"Neutral", "advanced_contact_shadow_thickness_m", 0.5, 0.02},
        {"Neutral", "advanced_contact_shadow_steps", 4, 24},
        {"Neutral", "advanced_sky_gradient_cube_resolution", 64, 128},
        {"Neutral", "advanced_sky_light_sample_count", 16, 64},
        {"Neutral", "tone_curve_neutral_compression_start_ratio", 0.3, 0.76},
        {"AgxPunchy", "tone_curve_agx_punchy_exponent", 2.0, 1.35},
        {"AgxPunchy", "tone_curve_agx_punchy_saturation", 0.0, 1.4},
        {"Gt", "tone_curve_gt_toe_exponent", 2.5, 1.33},
        {"Gt", "tone_curve_gt_pedestal_fraction", 0.1, 0.0},
        {"Gt7", "tone_curve_gt7_paper_white_nits", 600.0, 250.0},
        {"Gt7", "tone_curve_gt7_toe_strength", 2.5, 1.28},
        {"Gt7", "tone_curve_gt7_linear_section_fraction", 0.1, 0.444},
    };
    for (const LiveValue& Value : LiveValues) {
        INFO(Value.ToneMapper << " " << Value.Key);
        const render::ImageRgba8 Before = CaptureWith(core::Json{{"tone_mapper", Value.ToneMapper}});
        const render::ImageRgba8 Changed = CaptureWith(core::Json{{Value.Key, Value.Changed}});
        const render::ImageRgba8 After = CaptureWith(core::Json{{Value.Key, Value.Default}});
        (void)test::SaveTestImage("advanced_settings_" + Value.Key, Changed);
        CHECK(test::MeanAbsoluteDifference(Changed, Before) > 0.0);
        CHECK(test::MeanAbsoluteDifference(After, Before) == 0.0);
    }
    Engine.Shutdown();
}
