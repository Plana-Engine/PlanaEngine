#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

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

    void SendRootMotion(const core::Vec3& VelocityMps) {
        World.SendRequest(
            physics::CharacterRootMotionRequest{
                .Target = World.MakeRef(Walker),
                .WorldDeltaM = VelocityMps / static_cast<f32>(TicksPerSec),
            }
        );
    }

    [[nodiscard]] const physics::CharacterControllerRuntimeComponent& Run() const {
        return World.Get<physics::CharacterControllerRuntimeComponent>(Walker);
    }

    [[nodiscard]] f64 HeightM() const {
        return World.Get<world::TransformComponent>(Walker).Position.Y;
    }
};

}  // namespace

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
        REQUIRE(Scene.Run().JumpTakeoffRemainingSec > 0.0f);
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

TEST_CASE("Root motion moves a launched character again only after it lands", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.Controller().AirControlAccelerationMps2 = 0.0f;
    Scene.Step(30);
    const core::Vec3 RootVelocityMps{0.0f, 0.0f, -1.0f};

    Scene.Launch(core::Vec3{4.0f, 3.0f, 0.0f}, false);
    Scene.SendRootMotion(RootVelocityMps);
    Scene.Step(1);
    i32 TicksInAir = 0;
    while (!Scene.Run().IsGrounded) {
        REQUIRE(++TicksInAir < 120);
        CHECK(Scene.Run().VelocityMps.x == Catch::Approx(4.0f).margin(0.01f));
        CHECK(Scene.Run().VelocityMps.z == Catch::Approx(0.0f).margin(0.01f));
        Scene.SendRootMotion(RootVelocityMps);
        Scene.Step(1);
    }
    CHECK(TicksInAir > 10);

    Scene.SendRootMotion(RootVelocityMps);
    Scene.Step(1);
    CHECK(Scene.Run().VelocityMps.x == Catch::Approx(0.0f).margin(0.01f));
    CHECK(Scene.Run().VelocityMps.z == Catch::Approx(-1.0f).margin(0.01f));
}

TEST_CASE("The last of several launches in one tick wins", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.Step(30);
    Scene.Launch(core::Vec3{4.0f, 9.0f, 0.0f}, false);
    Scene.Launch(core::Vec3{-2.0f, 3.0f, 0.0f}, false);
    Scene.Step(1);
    CHECK(Scene.Run().VelocityMps.x == Catch::Approx(-2.0f).margin(0.05f));
    CHECK(Scene.Run().VelocityMps.y == Catch::Approx(3.0f).margin(0.2f));
}

TEST_CASE("A push without an upward part leaves the character on the ground", "[physics][character]") {
    WalkerOnFloor Scene;
    Scene.Step(30);
    Scene.Launch(core::Vec3{4.0f, 0.0f, 0.0f}, false);
    Scene.Step(1);
    CHECK(Scene.Run().VelocityMps.x == Catch::Approx(4.0f).margin(0.05f));
    CHECK(Scene.Run().IsGrounded);
    CHECK(Scene.Run().State == physics::CharacterMovementState::Grounded);
    Scene.Step(60);
    CHECK(Scene.Run().SpeedOverGroundMps < 0.01f);
}

TEST_CASE("A launch is lost while physics does not move the character", "[physics][character]") {
    const bool Disabled = GENERATE(false, true);
    CAPTURE(Disabled);
    WalkerOnFloor Scene;
    Scene.Step(30);
    const f64 GroundM = Scene.HeightM();

    if (Disabled) {
        Scene.Controller().Enabled = false;
    } else {
        Scene.World.AddOrReplace<physics::CharacterExternalControlComponent>(Scene.Walker);
    }
    Scene.Launch(core::Vec3{3.0f, 6.0f, 0.0f}, false);
    Scene.Step(3);

    if (Disabled) {
        Scene.Controller().Enabled = true;
    } else {
        Scene.World.Remove<physics::CharacterExternalControlComponent>(Scene.Walker);
    }
    for (i32 Tick = 0; Tick < 10; ++Tick) {
        Scene.Step(1);
        CHECK(Scene.HeightM() - GroundM < 0.01);
        CHECK(Scene.Run().SpeedOverGroundMps < 0.01f);
    }
}
