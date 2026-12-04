// Physical light units (ARCHITECTURE 3.3): lux / lumens / nits pre-exposed by the camera's EV100.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <nlohmann/json.hpp>
#include <numbers>
#include <string>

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
    // EV100 0 = 1 / 1.2; every stop halves the exposure.
    CHECK(lu::ExposureFromEv100(0.0f) == Catch::Approx(1.0f / 1.2f));
    CHECK(lu::ExposureFromEv100(15.0f) == Catch::Approx(1.0f / (1.2f * 32768.0f)));
    CHECK(lu::ExposureFromEv100(5.0f) / lu::ExposureFromEv100(6.0f) == Catch::Approx(2.0f));

    CHECK(lu::CandelaFromLumens(4.0f * std::numbers::pi_v<f32>) == Catch::Approx(1.0f));

    // A 60 degree (30 degree half-angle) fixture rated 1000 lm: on-axis candela of the cone is
    // 1000 / (2 pi (1 - cos 30)); the equivalent point light needs 4 pi times that.
    const f32 Engine = lu::SpotLumensFromFixtureLumens(1000.0f, 30.0f);
    const f32 FixtureCandela =
        1000.0f / (2.0f * std::numbers::pi_v<f32> * (1.0f - std::cos(std::numbers::pi_v<f32> / 6.0f)));
    CHECK(lu::CandelaFromLumens(Engine) == Catch::Approx(FixtureCandela));
    // A narrower cone with the same datasheet lumens is brighter on axis.
    CHECK(lu::SpotLumensFromFixtureLumens(1000.0f, 10.0f) > Engine);
}

TEST_CASE("Light units: v2 scenes with lights need the migration script", "[world][scene][lights]") {
    world::World SceneWorld;
    std::string Error;
    const nlohmann::json V2Sun = nlohmann::json::parse(R"({"schema_version": 2, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000d001", "name": "Sun",
         "components": {"DirectionalLight": {"intensity": 3.0}}}]})");
    CHECK_FALSE(world::SceneSerializer::LoadFromJson(SceneWorld, V2Sun, Error));
    CHECK(Error.find("no longer supported") != std::string::npos);

    const nlohmann::json V2Environment = nlohmann::json::parse(R"({"schema_version": 2, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000d002", "name": "Sky",
         "components": {"Environment": {"ibl_intensity": 1.0}}}]})");
    CHECK_FALSE(world::SceneSerializer::LoadFromJson(SceneWorld, V2Environment, Error));

    // Light-free v2 scenes mean the same thing in v3 and keep loading.
    const nlohmann::json V2Crate = nlohmann::json::parse(R"({"schema_version": 2, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000d003", "name": "Crate", "components": {"Transform": {}}}]})");
    CHECK(world::SceneSerializer::LoadFromJson(SceneWorld, V2Crate, Error));

    // The old unitless field names are gone from v3.
    const nlohmann::json V3OldField = nlohmann::json::parse(R"({"schema_version": 3, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000d004", "name": "Lamp",
         "components": {"PointLight": {"intensity": 10.0}}}]})");
    CHECK_FALSE(world::SceneSerializer::LoadFromJson(SceneWorld, V3OldField, Error));
}

TEST_CASE("Light units: RenderSync pre-exposes lights with the camera EV100", "[runtime][lights]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId CameraEntity = WorldRef.CreateEntity("Camera");
    WorldRef.AddOrReplace<world::TransformComponent>(CameraEntity);
    auto& Camera = WorldRef.AddOrReplace<world::CameraComponent>(CameraEntity);
    Camera.ExposureEv100 = 10.0f;

    const world::EntityId SunEntity = WorldRef.CreateEntity("Sun");
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(SunEntity).IlluminanceLux = 12288.0f;
    WorldRef.AddOrReplace<world::EnvironmentComponent>(SunEntity).SkyLuminanceNits = 2457.6f;

    const world::EntityId LampEntity = WorldRef.CreateEntity("Lamp");
    WorldRef.AddOrReplace<world::TransformComponent>(LampEntity);
    auto& Lamp = WorldRef.AddOrReplace<world::PointLightComponent>(LampEntity);
    Lamp.IntensityLm = 1228.8f * 4.0f * std::numbers::pi_v<f32>;

    // EV100 10 -> exposure 1 / 1228.8.
    render::RenderScene Scene = Engine.BuildWorldRenderScene({.WaitForAssets = false});
    CHECK(Scene.PostProcess.CameraExposureEv100 == Catch::Approx(10.0f));
    CHECK(Scene.Environment.SunIntensity == Catch::Approx(10.0f));
    CHECK(Scene.Environment.IblIntensity == Catch::Approx(2.0f));
    REQUIRE(Scene.LocalLights.size() == 1u);
    CHECK(Scene.LocalLights[0].Intensity == Catch::Approx(1.0f));

    // One stop brighter exposure (EV100 9) doubles every pre-exposed value; the lights themselves do not change.
    Camera.ExposureEv100 = 9.0f;
    Scene = Engine.BuildWorldRenderScene({.WaitForAssets = false});
    CHECK(Scene.Environment.SunIntensity == Catch::Approx(20.0f));
    CHECK(Scene.Environment.IblIntensity == Catch::Approx(4.0f));
    CHECK(Scene.LocalLights[0].Intensity == Catch::Approx(2.0f));

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
