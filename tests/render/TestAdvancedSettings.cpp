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
    SimWorld.AddOrReplace<world::TransformComponent>(
        Camera,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.5, 4.0}}
    );
    SimWorld.AddOrReplace<world::CameraComponent>(Camera).Order = 100;
    SimWorld.AddOrReplace<world::ProjectionComponent>(Camera);
    SimWorld.AddOrReplace<world::ExposureComponent>(Camera).Ev100 = 16.5f;

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Scale = core::Vec3{20.0f, 0.1f, 20.0f}}
    );
    SimWorld.AddOrReplace<world::MeshComponent>(Floor).MeshAssetPath = core::MeshPath{"engine://primitives/box"};
    const world::EntityId Ball = SimWorld.Spawn("Ball");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Ball,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.7, 0.0}}
    );
    SimWorld.AddOrReplace<world::MeshComponent>(Ball).MeshAssetPath = core::MeshPath{"engine://primitives/sphere"};

    const world::EntityId Environment = SimWorld.Spawn("Environment");
    SimWorld.AddOrReplace<world::TransformComponent>(Environment);
    SimWorld.AddOrReplace<world::EnvironmentComponent>(Environment);
    const world::EntityId Sun = SimWorld.Spawn("Sun");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Sun,
        world::TransformComponent{.Rotation = core::QuatFromPitchYawRollDeg({-35.0f, 60.0f, 0.0f})}
    );
    SimWorld.AddOrReplace<world::DirectionalLightComponent>(Sun).ContactShadowLengthM = 0.4f;
    const world::EntityId Spot = SimWorld.Spawn("Spot");
    world::TransformComponent SpotTransform{};
    SpotTransform.Position = core::WorldPosition64{2.0, 4.0, 0.0};
    SpotTransform.Rotation = core::QuatFromPitchYawRollDeg({-60.0f, 90.0f, 0.0f});
    SimWorld.AddOrReplace<world::TransformComponent>(Spot, SpotTransform);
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
    REQUIRE(Engine.PatchTuning("render", core::Json{{"AntiAliasing", "Fxaa"}, {"AutoExposureEnabled", false}}));
    SpawnLitScene(Engine.GetWorld());

    const auto CaptureWith = [&Engine](const core::Json& Patch) {
        REQUIRE(Engine.PatchTuning("render", Patch));
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };
    const std::vector<LiveValue> LiveValues{
        {.ToneMapper = "Neutral", .Key = "Advanced.SunShadowFilterScale", .Changed = 3.0, .Default = 1.0},
        {.ToneMapper = "Neutral", .Key = "Advanced.LocalShadowFilterScale", .Changed = 2.0, .Default = 1.0},
        {.ToneMapper = "Neutral", .Key = "Advanced.ContactShadowThicknessM", .Changed = 0.5, .Default = 0.02},
        {.ToneMapper = "Neutral", .Key = "Advanced.ContactShadowSteps", .Changed = 4, .Default = 24},
        {.ToneMapper = "Neutral", .Key = "Advanced.SkyGradientCubeResolution", .Changed = 64, .Default = 128},
        {.ToneMapper = "Neutral", .Key = "Advanced.SkyLightSampleCount", .Changed = 16, .Default = 64},
        {.ToneMapper = "Neutral", .Key = "ToneCurve.NeutralCompressionStartRatio", .Changed = 0.3, .Default = 0.76},
        {.ToneMapper = "AgxPunchy", .Key = "ToneCurve.AgxPunchyExponent", .Changed = 2.0, .Default = 1.35},
        {.ToneMapper = "AgxPunchy", .Key = "ToneCurve.AgxPunchySaturation", .Changed = 0.0, .Default = 1.4},
        {.ToneMapper = "Gt", .Key = "ToneCurve.GtToeExponent", .Changed = 2.5, .Default = 1.33},
        {.ToneMapper = "Gt", .Key = "ToneCurve.GtPedestalFraction", .Changed = 0.1, .Default = 0.0},
        {.ToneMapper = "Gt7", .Key = "ToneCurve.Gt7PaperWhiteNits", .Changed = 600.0, .Default = 250.0},
        {.ToneMapper = "Gt7", .Key = "ToneCurve.Gt7ToeStrength", .Changed = 2.5, .Default = 1.28},
        {.ToneMapper = "Gt7", .Key = "ToneCurve.Gt7LinearSectionFraction", .Changed = 0.1, .Default = 0.444},
    };
    for (const LiveValue& Value : LiveValues) {
        INFO(Value.ToneMapper << " " << Value.Key);
        const render::ImageRgba8 Before = CaptureWith(core::Json{{"ToneMapper", Value.ToneMapper}});
        const render::ImageRgba8 Changed = CaptureWith(core::Json{{Value.Key, Value.Changed}});
        const render::ImageRgba8 After = CaptureWith(core::Json{{Value.Key, Value.Default}});
        test::SaveTestImage("advanced_settings_" + Value.Key, Changed);
        CHECK(test::MeanAbsoluteDifference(Changed, Before) > 0.0);
        CHECK(test::MeanAbsoluteDifference(After, Before) == 0.0);
    }
    Engine.Shutdown();
}
