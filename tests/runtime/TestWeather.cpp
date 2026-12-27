#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <format>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestSimulationFingerprint.h"
#include "TestValueOf.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/weather/WeatherComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Approx;
using weather::WeatherComponent;

constexpr u32 TicksPerSec = 60;

struct WeatherGame {
    test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    world::EntityId Sky{};

    explicit WeatherGame(const char* Weather) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-weather-test");
        Config.DeterministicFrameDeltaSec = 1.0 / TicksPerSec;
        REQUIRE(Engine.Initialize(Config));
        world::World& World = Engine.GetWorld();
        const world::EntityId Camera = World.Spawn("Camera");
        World.AddOrReplace<world::TransformComponent>(Camera, world::TransformComponent{.Position = {0.0, 1.6, 0.0}});
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<world::ProjectionComponent>(Camera);
        Sky = World.Spawn("Weather");
        World.AddOrReplace<WeatherComponent>(Sky, Read(Weather));
        Step(1);
    }

    void Step(u32 Ticks) {
        REQUIRE(Engine.StepFrames(Ticks) == Ticks);
    }

    [[nodiscard]] WeatherComponent Read(const char* Weather) {
        const std::string Path = std::format("engine://prefabs/weather/{}.prefab.json", Weather);
        return test::ValueOf(
            Engine.GetWorld().ReadPrefabRoot<WeatherComponent>(core::PrefabPath(core::PathText{Path}))
        );
    }

    void TurnTo(const char* Weather, f32 ChangeSec) {
        WeatherComponent Wanted = Read(Weather);
        Wanted.ChangeSec = ChangeSec;
        Engine.GetWorld().AddOrReplace<WeatherComponent>(Sky, Wanted);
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
        return Engine.Inspect()["Audio"]["Weather"];
    }
};

}  // namespace

TEST_CASE("Rain is heard, and muffled under a roof", "[weather][runtime][audio]") {
    WeatherGame Game("rain");
    Game.Step(TicksPerSec);
    CHECK(Game.SoundGain("RainGain") == Approx(1.0f).margin(0.01));
    CHECK(Game.SoundGain("DownpourGain") < 0.1f);
    CHECK(Game.SoundGain("Openness") == 1.0f);

    world::World& World = Game.Engine.GetWorld();
    const world::EntityId Roof = World.Spawn("Roof");
    World.AddOrReplace<world::TransformComponent>(Roof, world::TransformComponent{.Position = {0.0, 4.0, 0.0}});
    World.AddOrReplace<physics::ColliderComponent>(Roof).HalfExtentsM = {20.0f, 0.1f, 20.0f};
    Game.Step(TicksPerSec);
    CHECK(Game.SoundGain("Openness") == 0.0f);

    Game.TurnTo("clear", 0.0f);
    Game.Step(2);
    CHECK(Game.SoundGain("RainGain") == 0.0f);
    CHECK(Game.Engine.GetAudioEngine().GetStreamCount() == 0u);
}
