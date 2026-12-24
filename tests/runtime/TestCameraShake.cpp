#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/gameplay/CameraShake.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr core::WorldPosition64 CameraAt{2.0, 1.5, 4.0};

[[nodiscard]] world::EntityId SpawnShakingCamera(runtime::Runtime& Engine) {
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.Spawn("ShakingCamera");
    World.AddOrReplace<world::TransformComponent>(Camera, world::TransformComponent{.Position = CameraAt});
    World.AddOrReplace<world::CameraComponent>(Camera).Order = 1;
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    World.AddOrReplace<gameplay::CameraShakeComponent>(Camera);
    return Camera;
}

[[nodiscard]] f64 DrawnOffsetM(runtime::Runtime& Engine) {
    const core::WorldPosition64 Drawn =
        Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true}).Camera.WorldOrigin;
    return std::hypot(Drawn.X - CameraAt.X, Drawn.Y - CameraAt.Y, Drawn.Z - CameraAt.Z);
}

void Shake(runtime::Runtime& Engine, f64 StrengthFraction) {
    REQUIRE(Engine.SendRecordedRequest("CameraShakeRequest", core::Json{{"strength_fraction", StrengthFraction}}));
}

[[nodiscard]] f64 LargestOffsetM(runtime::Runtime& Engine, u32 Frames) {
    f64 Largest = 0.0;
    for (u32 Frame = 0; Frame < Frames; ++Frame) {
        REQUIRE(Engine.StepFrame());
        Largest = std::max(Largest, DrawnOffsetM(Engine));
    }
    return Largest;
}

}  // namespace

TEST_CASE("A shake moves only the drawn view and fades out", "[runtime][camera]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-shake");
    Config.DeterministicFrameDeltaSec = 1.0 / 60.0;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const world::EntityId Camera = SpawnShakingCamera(Engine);
    CHECK(LargestOffsetM(Engine, 3) == 0.0);

    Shake(Engine, 1.0);
    const f64 Strong = LargestOffsetM(Engine, 12);
    CHECK(Strong > 0.02);
    CHECK(Strong < 0.08 * 1.5);
    CHECK(Engine.GetWorld().Get<world::TransformComponent>(Camera).Position.X == CameraAt.X);
    CHECK(Engine.GetWorld().Get<world::TransformComponent>(Camera).Position.Y == CameraAt.Y);

    // The default shake ends after 0.6 s.
    REQUIRE(Engine.StepFrames(40) == 40u);
    CHECK(LargestOffsetM(Engine, 10) == 0.0);

    Shake(Engine, 0.3);
    const f64 Weak = LargestOffsetM(Engine, 12);
    CHECK(Weak > 0.0);
    CHECK(Weak < Strong * 0.5);
    Engine.Shutdown();
}

TEST_CASE("A shaking view stands still while the simulation is paused", "[runtime][camera]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-shake-paused");
    Config.DeterministicFrameDeltaSec = 1.0 / 60.0;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(SpawnShakingCamera(Engine).IsValid());
    Shake(Engine, 1.0);
    REQUIRE(Engine.StepFrames(5) == 5u);
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    const f64 Held = DrawnOffsetM(Engine);
    CHECK(Held > 0.0);
    REQUIRE(Engine.StepFrames(20) == 20u);
    CHECK(DrawnOffsetM(Engine) == Held);
    Engine.Shutdown();
}
