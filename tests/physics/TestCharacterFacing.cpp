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
        constexpr f64 DeltaSec = 1.0 / 60.0;
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            test::SyncPhysicsFromWorld(Physics, World, DeltaSec);
            test::StepPhysics(Physics, World, DeltaSec);
            test::SyncPhysicsToWorld(Physics, World);
        }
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
        return core::YawRadOf(World.Get<world::TransformComponent>(Walker).GetForward());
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
    CHECK(Scene.Run().SpeedOverGroundMps < 0.01f);
}

TEST_CASE("The facing response quickens only a character that is asked to face somewhere", "[physics][character]") {
    const auto SpeedAfter = [](bool IsFacing, f32 ResponseScale) {
        WalkerOnFloor Scene;
        Scene.Controller().GroundAccelerationMps2 = 4.0f;
        Scene.Controller().FacingResponseScale = ResponseScale;
        Scene.Step(30);
        if (IsFacing) {
            Scene.MoveInput().FacingYawRad = core::Radians{0.0f};
        }
        Scene.MoveInput().MoveInput = core::Vec2{0.0f, 1.0f};
        Scene.MoveInput().MoveSpeedMps = 3.0f;
        Scene.Step(15);
        return Scene.Run().SpeedOverGroundMps;
    };
    const f32 Normal = SpeedAfter(false, 1.0f);
    CHECK(SpeedAfter(false, 2.0f) == Catch::Approx(Normal));
    CHECK(SpeedAfter(true, 1.0f) == Catch::Approx(Normal));
    CHECK(SpeedAfter(true, 2.0f) == Catch::Approx(2.0f * Normal).epsilon(0.05));
}
