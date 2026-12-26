#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestSimulationFingerprint.h"
#include "TestValueOf.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/weather/WeatherComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Approx;
using weather::WeatherKind;

constexpr u32 TicksPerSec = 60;

struct WeatherGame {
    test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    world::EntityId Sky{};

    explicit WeatherGame(WeatherKind Kind)
        : WeatherGame(weather::WeatherComponent{.Kind = Kind}) {}

    explicit WeatherGame(const weather::WeatherComponent& Weather) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-weather-test");
        Config.DeterministicFrameDeltaSec = 1.0 / TicksPerSec;
        REQUIRE(Engine.Initialize(Config));
        world::World& World = Engine.GetWorld();
        const world::EntityId Camera = World.Spawn("Camera");
        World.AddOrReplace<world::TransformComponent>(Camera, world::TransformComponent{.Position = {0.0, 1.6, 0.0}});
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<world::ProjectionComponent>(Camera);
        Sky = World.Spawn("Weather");
        World.AddOrReplace<weather::WeatherComponent>(Sky, Weather);
        Step(1);
    }

    void Step(u32 Ticks) {
        REQUIRE(Engine.StepFrames(Ticks) == Ticks);
    }

    void TurnTo(WeatherKind Kind, f32 ChangeSec) {
        Engine.GetWorld().AddOrReplace<weather::WeatherComponent>(
            Sky,
            weather::WeatherComponent{.Kind = Kind, .ChangeSec = ChangeSec}
        );
    }

    [[nodiscard]] const weather::WeatherRuntimeComponent& Now() {
        const auto* const Found = std::as_const(Engine.GetWorld()).TryGet<weather::WeatherRuntimeComponent>(Sky);
        REQUIRE(Found != nullptr);
        return *Found;
    }

    [[nodiscard]] f32 SoundGain(const char* Name) {
        return test::ValueOf(Engine.GetAudioEngine().IsInitialized() ? Sounds()[Name].AsF32() : std::nullopt);
    }

    [[nodiscard]] core::Json Sounds() {
        return Engine.Inspect()["audio"]["weather"];
    }
};

}  // namespace

TEST_CASE("A scene starts in the middle of its weather", "[weather][runtime]") {
    WeatherGame Rainy(WeatherKind::Rain);
    CHECK(Rainy.Now().Now.RainPerHourMm == weather::WeatherTuningParams{}.Rain.RainPerHourMm);
    CHECK(Rainy.Now().GroundWetnessRatio == 1.0f);
    CHECK(Rainy.Now().PuddleFillRatio > 0.5f);
    CHECK(Rainy.Now().SnowCoverRatio == 0.0f);

    WeatherGame Snowy(WeatherKind::Snow);
    CHECK(Snowy.Now().SnowCoverRatio == 1.0f);
    CHECK(Snowy.Now().GroundWetnessRatio == 0.0f);
}

TEST_CASE("A new kind of weather comes gradually and the ground follows more slowly", "[weather][runtime]") {
    const weather::WeatherTuningParams Tuning{};
    WeatherGame Game(WeatherKind::Clear);
    Game.TurnTo(WeatherKind::Rain, 10.0f);
    Game.Step(5 * TicksPerSec);
    CHECK(Game.Now().Now.RainPerHourMm == Approx(0.5f * Tuning.Rain.RainPerHourMm).margin(0.1));
    CHECK(Game.Now().PuddleFillRatio < 0.1f);
    Game.Step(6 * TicksPerSec);
    CHECK(Game.Now().Now.RainPerHourMm == Tuning.Rain.RainPerHourMm);
    CHECK(Game.Now().Now.CloudCoverRatio == Tuning.Rain.CloudCoverRatio);
    CHECK(Game.Now().PuddleFillRatio < 0.2f);
    Game.Step(static_cast<u32>(Tuning.PuddleFillSec) * TicksPerSec);
    CHECK(Game.Now().GroundWetnessRatio == 1.0f);
    CHECK(Game.Now().PuddleFillRatio == 1.0f);

    // Turning back in the middle of a change starts from what there is.
    Game.TurnTo(WeatherKind::Clear, 10.0f);
    Game.Step(5 * TicksPerSec);
    const f32 Easing = Game.Now().Now.RainPerHourMm;
    Game.TurnTo(WeatherKind::Rain, 10.0f);
    Game.Step(1);
    CHECK(Game.Now().Now.RainPerHourMm == Approx(Easing).margin(0.05));

    Game.TurnTo(WeatherKind::Clear, 0.0f);
    Game.Step(static_cast<u32>(Tuning.PuddleDrySec + 1.0f) * TicksPerSec);
    CHECK(Game.Now().Now.RainPerHourMm == 0.0f);
    CHECK(Game.Now().GroundWetnessRatio == 0.0f);
    CHECK(Game.Now().PuddleFillRatio == 0.0f);
}

TEST_CASE("A value that the scene sets takes the place of the kind's own", "[weather][runtime]") {
    const weather::WeatherConditions Rain = weather::WeatherTuningParams{}.Rain;
    WeatherGame Game(WeatherKind::Rain);
    auto& Weather = Game.Engine.GetWorld().Get<weather::WeatherComponent>(Game.Sky);
    Weather.SnowPerHourMm = 2.0f;
    Weather.FogDensityPerM = 0.0f;
    Game.Step(1);
    CHECK(Game.Now().Now.RainPerHourMm == Rain.RainPerHourMm);
    CHECK(Game.Now().Now.SnowPerHourMm == 2.0f);
    CHECK(Game.Now().Now.FogDensityPerM == 0.0f);
    CHECK(Game.Now().Now.CloudCoverRatio == Rain.CloudCoverRatio);

    Weather.SnowPerHourMm.reset();
    Game.Step(1);
    CHECK(Game.Now().Now.SnowPerHourMm == 0.0f);

    // Another time to change in does not start a finished change again.
    Weather = weather::WeatherComponent{.Kind = WeatherKind::Snow, .ChangeSec = 1.0f};
    Game.Step(2 * TicksPerSec);
    Weather.ChangeSec = 30.0f;
    Game.Step(1);
    CHECK(Game.Now().Now == weather::WeatherTuningParams{}.Snow);
    Weather = weather::WeatherComponent{.Kind = WeatherKind::Rain, .ChangeSec = 0.0f};
    Game.Step(1);

    // A set value comes as gradually as the kind that changes with it, and stays.
    Weather = weather::WeatherComponent{.Kind = WeatherKind::Clear, .ChangeSec = 10.0f, .PuddleFillRatio = 0.5f};
    const f32 FillBefore = Game.Now().PuddleFillRatio;
    Game.Step(5 * TicksPerSec);
    CHECK(Game.Now().PuddleFillRatio == Approx((FillBefore + 0.5f) * 0.5f).margin(0.02));
    Game.Step(500 * TicksPerSec);
    CHECK(Game.Now().PuddleFillRatio == 0.5f);
    CHECK(Game.Now().GroundWetnessRatio == 0.0f);
    CHECK(Game.Now().Now == weather::WeatherTuningParams{}.Clear);
}

TEST_CASE("The street after the rain is clear weather with full puddles from the start", "[weather][runtime]") {
    weather::WeatherComponent AfterRain{.Kind = WeatherKind::Clear};
    AfterRain.PuddleFillRatio = 1.0f;
    AfterRain.GroundWetnessRatio = 1.0f;
    WeatherGame Game(AfterRain);
    CHECK(Game.Now().PuddleFillRatio == 1.0f);
    CHECK(Game.Now().GroundWetnessRatio == 1.0f);
    CHECK(Game.Now().Now.RainPerHourMm == 0.0f);
}

TEST_CASE("Wind comes in gusts and rain in spells around the strength of the weather", "[weather][runtime]") {
    WeatherGame Game(WeatherKind::Storm);
    CHECK(Game.Now().GustScale == Approx(1.0f).margin(0.02));
    constexpr u32 AgeSec = 300;
    f32 WindSum = 0.0f;
    f32 WeakestGust = 1.0f;
    f32 StrongestGust = 1.0f;
    f32 LightestSpell = 1.0f;
    f32 HeaviestSpell = 1.0f;
    f32 LargestStep = 0.0f;
    f32 Before = 1.0f;
    for (u32 Tick = 0; Tick < AgeSec * TicksPerSec; ++Tick) {
        Game.Step(1);
        const weather::WeatherRuntimeComponent& Now = Game.Now();
        WindSum += Now.GustScale;
        WeakestGust = std::min(WeakestGust, Now.GustScale);
        StrongestGust = std::max(StrongestGust, Now.GustScale);
        LightestSpell = std::min(LightestSpell, Now.SpellScale);
        HeaviestSpell = std::max(HeaviestSpell, Now.SpellScale);
        LargestStep = std::max(LargestStep, std::abs(Now.GustScale - Before));
        Before = Now.GustScale;
        REQUIRE(glm::length(Now.WindVelocityMps) == Approx(Now.Now.WindSpeedMps * Now.GustScale));
    }
    INFO("gusts " << WeakestGust << " to " << StrongestGust << ", spells " << LightestSpell << " to " << HeaviestSpell);
    CHECK(WindSum / (AgeSec * TicksPerSec) == Approx(1.0f).margin(0.1));
    CHECK(WeakestGust < 0.75f);
    CHECK(StrongestGust > 1.35f);
    CHECK(StrongestGust < 2.0f);
    CHECK(LightestSpell < 0.75f);
    CHECK(HeaviestSpell > 1.3f);
    CHECK(LargestStep < 0.05f);
}

TEST_CASE("The weather blows where the wind of the environment blows, as unevenly", "[weather][runtime]") {
    WeatherGame Game(WeatherKind::Storm);
    CHECK(Game.Now().WindVelocityMps.z < -1.0f);

    world::World& World = Game.Engine.GetWorld();
    const world::EntityId Sky = World.Spawn("Sky");
    World.AddOrReplace<world::EnvironmentComponent>(
        Sky,
        world::EnvironmentComponent{.WindYawDeg = core::Degrees{-90.0f}, .WindGustStrength = 0.0f}
    );
    Game.Step(10 * TicksPerSec);
    const weather::WeatherRuntimeComponent& Now = Game.Now();
    CHECK(Now.WindVelocityMps.x == Approx(Now.Now.WindSpeedMps));
    CHECK(Now.WindVelocityMps.z == Approx(0.0f).margin(1e-3));
}

TEST_CASE("Weather reaches the render scene, and a scene without it draws none", "[weather][runtime]") {
    WeatherGame Game(WeatherKind::Storm);
    const render::RenderScene Stormy = Game.Engine.BuildWorldRenderScene();
    CHECK(Stormy.Environment.CloudCover == 1.0f);
    CHECK(Stormy.Environment.GetSunIntensityBelowClouds() == 0.0f);
    CHECK(Stormy.Weather.RainMmPerHour > 0.0f);
    CHECK(Stormy.Weather.StopsAtRoofs());

    Game.Engine.GetWorld().Despawn(Game.Sky);
    Game.Step(1);
    const render::RenderScene Calm = Game.Engine.BuildWorldRenderScene();
    CHECK(Calm.Environment.CloudCover == 0.0f);
    CHECK_FALSE(Calm.Weather.StopsAtRoofs());
    CHECK(glm::length(Stormy.Wind.VelocityMps) > glm::length(Calm.Wind.VelocityMps));
}

TEST_CASE("Weather and its lightning come back the same after a rewind", "[weather][runtime][rewind]") {
    WeatherGame Game(WeatherKind::Storm);
    Game.TurnTo(WeatherKind::Snow, 4.0f);
    Game.Step(8 * TicksPerSec);
    const f64 SeenAtSec = Game.Engine.GetRewindTimeline().CurrentSec;
    const std::string Seen = test::FingerprintSimulationState(Game.Engine);
    Game.TurnTo(WeatherKind::Clear, 1.0f);
    Game.Step(5 * TicksPerSec);
    CHECK(test::FingerprintSimulationState(Game.Engine) != Seen);
    REQUIRE(Game.Engine.RewindTo(SeenAtSec));
    while (Game.Engine.GetRewindTimeline().Seeking) {
        REQUIRE(Game.Engine.StepFrame());
    }
    CHECK(test::FingerprintSimulationState(Game.Engine) == Seen);
}

TEST_CASE("A storm has lightning, flashing for less than a second", "[weather][runtime]") {
    WeatherGame Game(WeatherKind::Storm);
    u32 Flashes = 0;
    for (u32 Tick = 0; Tick < 120 * TicksPerSec; ++Tick) {
        Game.Step(1);
        const weather::WeatherRuntimeComponent& Now = Game.Now();
        Flashes += Now.LightningAgeSec == 0.0f ? 1u : 0u;
        if (Now.LightningAgeSec > 1.0f) {
            CHECK(weather::LightningBrightness(Now.LightningAgeSec, Now.LightningSeed) == 0.0f);
        }
    }
    CHECK(Flashes >= 4u);
    CHECK(Flashes <= 25u);
    for (u32 Seed = 0; Seed < 64u; ++Seed) {
        CHECK(weather::LightningBrightness(0.0f, Seed) == 1.0f);
        CHECK(weather::LightningBrightness(1.0f, Seed) == 0.0f);
    }
}

TEST_CASE("Rain is heard, and muffled under a roof", "[weather][runtime][audio]") {
    WeatherGame Game(WeatherKind::Rain);
    Game.Step(TicksPerSec);
    CHECK(Game.SoundGain("rain_gain") == Approx(1.0f).margin(0.01));
    CHECK(Game.SoundGain("downpour_gain") < 0.1f);
    CHECK(Game.SoundGain("openness") == 1.0f);

    world::World& World = Game.Engine.GetWorld();
    const world::EntityId Roof = World.Spawn("Roof");
    World.AddOrReplace<world::TransformComponent>(Roof, world::TransformComponent{.Position = {0.0, 4.0, 0.0}});
    World.AddOrReplace<physics::ColliderComponent>(Roof).HalfExtentsM = {20.0f, 0.1f, 20.0f};
    Game.Step(TicksPerSec);
    CHECK(Game.SoundGain("openness") == 0.0f);

    Game.TurnTo(WeatherKind::Clear, 0.0f);
    Game.Step(2);
    CHECK(Game.SoundGain("rain_gain") == 0.0f);
    CHECK(Game.Engine.GetAudioEngine().GetStreamCount() == 0u);
}
