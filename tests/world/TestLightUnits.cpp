#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <string>

#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/LightUnits.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("Light units: EV100 exposure and lumen conversions", "[world][lights]") {
    namespace lu = world::light_units;
    CHECK(lu::ExposureFromEv100(0.0f) == Catch::Approx(1.0f / 1.2f));
    CHECK(lu::ExposureFromEv100(15.0f) == Catch::Approx(1.0f / (1.2f * 32768.0f)));
    CHECK(lu::ExposureFromEv100(5.0f) / lu::ExposureFromEv100(6.0f) == Catch::Approx(2.0f));
    const f32 Night = lu::ExposureFromEv100(6.5f);
    const f32 Day = lu::ExposureFromEv100(lu::SunnyDayEv100);
    CHECK(lu::WeightedExposure(Night, 1.0f) == Night);
    CHECK(lu::WeightedExposure(Night, 0.0f) == Catch::Approx(Day));
    CHECK(lu::WeightedExposure(Night, 0.5f) == Catch::Approx(Day * 16.0f));
    CHECK(lu::WeightedExposure(Day, 0.3f) == Catch::Approx(Day));

    CHECK(lu::CandelaFromLumens(4.0f * std::numbers::pi_v<f32>) == Catch::Approx(1.0f));

    const f32 Engine = lu::SpotLumensFromFixtureLumens(1000.0f, 30.0f);
    const f32 FixtureCandela =
        1000.0f / (2.0f * std::numbers::pi_v<f32> * (1.0f - std::cos(std::numbers::pi_v<f32> / 6.0f)));
    CHECK(lu::CandelaFromLumens(Engine) == Catch::Approx(FixtureCandela));
    CHECK(lu::SpotLumensFromFixtureLumens(1000.0f, 10.0f) > Engine);
}

TEST_CASE("Light units: the old unitless light fields are gone", "[world][scene][lights]") {
    world::World SceneWorld;
    const core::Json OldField = plana::test::ParseJsonText(R"({"schema_version": 5, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000d004", "name": "Lamp",
         "components": {"PointLight": {"intensity": 10.0}}}]})");
    CHECK_FALSE(world::SceneSerializer::FromJson(SceneWorld, OldField));
}

TEST_CASE("Light units: the extraction pre-exposes lights with the camera EV100", "[world][runtime][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId CameraEntity = WorldRef.Spawn("Camera");
    WorldRef.AddOrReplace<world::TransformComponent>(CameraEntity);
    WorldRef.AddOrReplace<world::CameraComponent>(CameraEntity);
    WorldRef.AddOrReplace<world::ExposureComponent>(CameraEntity).Ev100 = 10.0f;

    const world::EntityId SunEntity = WorldRef.Spawn("Sun");
    WorldRef.AddOrReplace<world::TransformComponent>(SunEntity);
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(SunEntity).IlluminanceLux = 12288.0f;
    WorldRef.AddOrReplace<world::EnvironmentComponent>(SunEntity).SkyLuminanceNits = 2457.6f;

    const world::EntityId LampEntity = WorldRef.Spawn("Lamp");
    WorldRef.AddOrReplace<world::TransformComponent>(LampEntity);
    auto& Lamp = WorldRef.AddOrReplace<world::PointLightComponent>(LampEntity);
    Lamp.IntensityLm = 1228.8f * 4.0f * std::numbers::pi_v<f32>;

    render::RenderScene Scene = Engine.BuildWorldRenderScene({.WaitForAssets = false});
    CHECK(Scene.PostProcess.CameraExposureEv100 == Catch::Approx(10.0f));
    CHECK(Scene.Environment.SunIntensity == Catch::Approx(10.0f));
    CHECK(Scene.Environment.IblIntensity == Catch::Approx(2.0f));
    REQUIRE(Scene.LocalLights.size() == 1u);
    CHECK(Scene.LocalLights[0].Intensity == Catch::Approx(1.0f));

    WorldRef.Get<world::ExposureComponent>(CameraEntity).Ev100 = 9.0f;
    Scene = Engine.BuildWorldRenderScene({.WaitForAssets = false});
    CHECK(Scene.Environment.SunIntensity == Catch::Approx(20.0f));
    CHECK(Scene.Environment.IblIntensity == Catch::Approx(4.0f));
    CHECK(Scene.LocalLights[0].Intensity == Catch::Approx(2.0f));

    Engine.Shutdown();
}

TEST_CASE("Light units: a scene without a visible light entity is dark", "[world][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    world::World& WorldRef = Engine.GetWorld();
    CHECK(Engine.BuildWorldRenderScene({.WaitForAssets = false}).Environment.SunIntensity == 0.0f);

    const world::EntityId Lamp = WorldRef.Spawn("Lamp");
    WorldRef.AddOrReplace<world::TransformComponent>(Lamp);
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(Lamp);
    WorldRef.AddOrReplace<world::PointLightComponent>(Lamp);
    WorldRef.SyncTransforms();
    const render::RenderScene Lit = Engine.BuildWorldRenderScene({.WaitForAssets = false});
    CHECK(Lit.Environment.SunIntensity > 0.0f);
    CHECK(Lit.LocalLights.size() == 1u);

    WorldRef.AddOrReplace<world::VisibilityComponent>(
        Lamp,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    WorldRef.SyncTransforms();
    const render::RenderScene Dark = Engine.BuildWorldRenderScene({.WaitForAssets = false});
    CHECK(Dark.Environment.SunIntensity == 0.0f);
    CHECK(Dark.LocalLights.empty());

    Engine.Shutdown();
}

TEST_CASE(
    "Light units: the sun is the first visible directional light, shining along its entity's forward",
    "[world][lights]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Off = WorldRef.Spawn("Off");
    WorldRef.AddOrReplace<world::TransformComponent>(Off);
    auto& OffLight = WorldRef.AddOrReplace<world::DirectionalLightComponent>(Off);
    WorldRef.AddOrReplace<world::VisibilityComponent>(
        Off,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    OffLight.Color = core::Vec3{1.0f, 0.0f, 0.0f};
    const world::EntityId Sun = WorldRef.Spawn("Sun");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Sun,
        world::TransformComponent{.Rotation = core::RotationFacing(-core::Axis::Up)}
    );
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(Sun).Color = core::Vec3{0.0f, 1.0f, 0.0f};
    WorldRef.SyncTransforms();

    const render::RenderScene Scene = Engine.BuildWorldRenderScene({.WaitForAssets = false});
    CHECK(Scene.SunDirection.y == Catch::Approx(1.0f));
    CHECK(Scene.Environment.SunColor.x == Catch::Approx(0.0f));
    CHECK(Scene.Environment.SunColor.y == Catch::Approx(1.0f));

    Engine.Shutdown();
}
