#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <numbers>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr f32 HalfPi = std::numbers::pi_v<f32> * 0.5f;

// A character standing on a wide floor.
struct WalkerOnFloor {
    test::ScopedConsoleSilence ConsoleSilence;
    core::JobSystem Jobs;
    world::World World;
    physics::PhysicsWorld Physics;
    world::EntityId Walker{};
    i32 TicksPerSec = 60;

    WalkerOnFloor() {
        Jobs.Initialize(2);
        physics::PhysicsWorld::RegisterComponents(World);
        Physics.Initialize(Jobs);
        const world::EntityId Floor = World.Spawn("Floor");
        World.AddOrReplace<world::TransformComponent>(
            Floor,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, -0.5, 0.0}}
        );
        World.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = core::Vec3{100.0f, 0.5f, 100.0f};
        Walker = World.Spawn("Walker");
        World.AddOrReplace<world::TransformComponent>(Walker);
        World.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        World.AddOrReplace<physics::CharacterMoveInputComponent>(Walker);
    }

    ~WalkerOnFloor() {
        Physics.Shutdown();
        Jobs.Shutdown();
    }

    WalkerOnFloor(const WalkerOnFloor&) = delete;
    WalkerOnFloor& operator=(const WalkerOnFloor&) = delete;

    void Step(i32 Ticks) {
        const f64 DeltaSec = 1.0 / TicksPerSec;
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            test::SyncPhysicsFromWorld(Physics, World, DeltaSec);
            test::StepPhysics(Physics, World, DeltaSec);
            test::SyncPhysicsToWorld(Physics, World);
        }
    }

    void Launch(const core::Vec3& VelocityMps, bool KeepHorizontal) {
        World.SendRequest(
            physics::CharacterLaunchRequest{
                .Target = World.MakeRef(Walker),
                .VelocityMps = VelocityMps,
                .KeepHorizontal = KeepHorizontal,
            }
        );
    }

    void Jump() {
        World.SendRequest(physics::CharacterJumpRequest{.Target = World.MakeRef(Walker)});
    }

    [[nodiscard]] physics::CharacterControllerComponent& Controller() {
        return World.Get<physics::CharacterControllerComponent>(Walker);
    }

    [[nodiscard]] physics::CharacterMoveInputComponent& MoveInput() {
        return World.Get<physics::CharacterMoveInputComponent>(Walker);
    }

    [[nodiscard]] const physics::CharacterControllerRuntimeComponent& Run() const {
        return World.Get<physics::CharacterControllerRuntimeComponent>(Walker);
    }

    [[nodiscard]] f32 YawRad() const {
        return core::YawOf(World.Get<world::TransformComponent>(Walker).GetForward());
    }

    [[nodiscard]] f64 HeightM() const {
        return World.Get<world::TransformComponent>(Walker).Position.Y;
    }
};

}  // namespace

TEST_CASE("A character faces the asked yaw while it walks another way", "[physics][character]") {
    const bool FaceBeforeAccelerating = GENERATE(false, true);
    const f32 AnimationBlend = GENERATE(0.0f, 1.0f);
    CAPTURE(FaceBeforeAccelerating, AnimationBlend);
    WalkerOnFloor Scene;
    Scene.Controller().FaceBeforeAccelerating = FaceBeforeAccelerating;
    Scene.Controller().TurnFollowsAnimationBlend = AnimationBlend;
    Scene.MoveInput().MoveInput = core::Vec2{0.0f, 1.0f};
    Scene.MoveInput().MoveSpeedMps = 2.0f;
    for (const f32 FacingRad : {HalfPi, -HalfPi, std::numbers::pi_v<f32>}) {
        CAPTURE(FacingRad);
        Scene.MoveInput().FacingYawRad = core::Radians{FacingRad};
        for (i32 Tick = 0; Tick < 120; ++Tick) {
            const f32 TurnRad = core::WrapSignedRad(FacingRad - Scene.YawRad());
            Scene.World.SendRequest(
                physics::CharacterAnimationTurnRequest{
                    .Target = Scene.World.MakeRef(Scene.Walker),
                    .YawDeltaRad = std::clamp(TurnRad, -0.1f, 0.1f),
                }
            );
            Scene.Step(1);
        }
        CHECK(std::abs(core::WrapSignedRad(Scene.YawRad() - FacingRad)) < 0.02f);
        CHECK(Scene.Run().VelocityMps.z == Catch::Approx(-2.0f).margin(0.05f));
        CHECK(std::abs(Scene.Run().VelocityMps.x) < 0.05f);
    }

    Scene.MoveInput().FacingYawRad.reset();
    Scene.Controller().TurnFollowsAnimationBlend = 0.0f;
    Scene.Step(120);
    CHECK(std::abs(Scene.YawRad()) < 0.02f);
}

TEST_CASE("A standing character turns to the asked yaw at its turn speed", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.Controller().TurnSpeedDegPerSec = 180.0f;
    Scene.Step(30);
    Scene.MoveInput().FacingYawRad = core::Radians{HalfPi};
    Scene.Step(10);
    CHECK(glm::degrees(Scene.YawRad()) == Catch::Approx(30.0f).margin(0.5f));
    Scene.Step(120);
    CHECK(Scene.YawRad() == Catch::Approx(HalfPi).margin(0.02f));
    CHECK(Scene.Run().HorizontalSpeedMps < 0.01f);
}

TEST_CASE("A launched character leaves the ground and flies one arc at every tick rate", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.TicksPerSec = GENERATE(30, 60, 120);
    CAPTURE(Scene.TicksPerSec);
    Scene.Controller().GravityScale = 1.0f;
    Scene.Step(Scene.TicksPerSec);
    REQUIRE(Scene.Run().IsGrounded);
    const f64 GroundM = Scene.HeightM();

    Scene.Launch(core::Vec3{0.0f, 5.0f, 0.0f}, false);
    Scene.Step(1);
    CHECK_FALSE(Scene.Run().IsGrounded);
    CHECK_FALSE(Scene.Run().SteppingDown);
    CHECK(Scene.Run().State == physics::CharacterMovementState::Jumping);
    Scene.Step(Scene.TicksPerSec / 2 - 1);
    const f64 GravityMps2 = physics::PhysicsWorldConfig{}.Gravity.y;
    CHECK(Scene.HeightM() - GroundM == Catch::Approx(5.0 * 0.5 + 0.5 * GravityMps2 * 0.5 * 0.5).margin(0.005));
}

TEST_CASE("A launch lower than the step-down height still leaves the ground", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.Step(30);
    const f64 GroundM = Scene.HeightM();
    REQUIRE(Scene.Controller().StickToFloorStepDownM > 0.2f);

    Scene.Launch(core::Vec3{0.0f, 1.5f, 0.0f}, false);
    f64 HighestM = 0.0;
    for (i32 Tick = 0; Tick < 6; ++Tick) {
        Scene.Step(1);
        CHECK_FALSE(Scene.Run().IsGrounded);
        HighestM = std::max(HighestM, Scene.HeightM() - GroundM);
    }
    CHECK(HighestM > 0.07);
    Scene.Step(60);
    CHECK(Scene.Run().IsGrounded);
}

TEST_CASE("A launch replaces the velocity, or keeps the horizontal part when asked", "[physics][character]") {
    const bool KeepHorizontal = GENERATE(false, true);
    CAPTURE(KeepHorizontal);
    WalkerOnFloor Scene;
    Scene.MoveInput().MoveInput = core::Vec2{0.0f, 1.0f};
    Scene.MoveInput().MoveSpeedMps = 4.0f;
    Scene.Step(60);
    REQUIRE(Scene.Run().VelocityMps.z == Catch::Approx(-4.0f).margin(0.05f));

    Scene.Launch(core::Vec3{3.0f, 6.0f, 0.0f}, KeepHorizontal);
    Scene.Step(1);
    CHECK(Scene.Run().VelocityMps.x == Catch::Approx(3.0f).margin(0.05f));
    CHECK(Scene.Run().VelocityMps.z == Catch::Approx(KeepHorizontal ? -4.0f : 0.0f).margin(0.05f));
    CHECK(Scene.Run().VelocityMps.y > 5.0f);
}

TEST_CASE("A falling character can be launched back up", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.World.SendRequest(
        physics::TeleportRequest{
            .Target = Scene.World.MakeRef(Scene.Walker),
            .Position = core::WorldPosition64{0.0, 20.0, 0.0},
        }
    );
    Scene.Step(40);
    REQUIRE(Scene.Run().VelocityMps.y < -4.0f);
    Scene.Launch(core::Vec3{0.0f, 5.0f, 0.0f}, true);
    Scene.Step(1);
    CHECK(Scene.Run().VelocityMps.y == Catch::Approx(5.0f).margin(0.2f));
}

TEST_CASE("No jump is left over after a launch", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.Controller().JumpTakeoffDelaySec = GENERATE(0.0f, 0.1f);
    CAPTURE(Scene.Controller().JumpTakeoffDelaySec);
    Scene.Controller().CoyoteTimeSec = 0.2f;
    Scene.Step(30);

    Scene.Jump();
    if (Scene.Controller().JumpTakeoffDelaySec > 0.0f) {
        Scene.Step(2);
        REQUIRE(Scene.Run().JumpTakeoffTimerSec > 0.0f);
    }
    Scene.Launch(core::Vec3{0.0f, 2.0f, 0.0f}, false);
    Scene.Step(1);
    f32 PreviousRiseMps = Scene.Run().VelocityMps.y;
    CHECK(PreviousRiseMps < 2.0f);
    for (i32 Tick = 0; Tick < 10; ++Tick) {
        Scene.Jump();
        Scene.Step(1);
        CHECK(Scene.Run().VelocityMps.y < PreviousRiseMps);
        PreviousRiseMps = Scene.Run().VelocityMps.y;
    }
}
