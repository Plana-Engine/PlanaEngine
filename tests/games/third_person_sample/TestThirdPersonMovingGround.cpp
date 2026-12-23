#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "TestValueOf.h"
#include "ThirdPersonSampleSession.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/physics/PhysicsComponents.h"

namespace plana {
namespace {

using asset::HumanoidBoneId;
using test::ThirdPersonSampleSession;

constexpr core::Vec3 PlatformHalfExtentsM{5.0f, 0.25f, 12.0f};

// The player stands on a kinematic box far from the rest of the level.
struct PlatformRide {
    ThirdPersonSampleSession Session{false};
    world::EntityId Platform{};

    PlatformRide() {
        REQUIRE(Session.Initialized);
        world::World& World = Session.Engine.GetWorld();
        const core::WorldPosition64 Start{300.0, 20.0, 300.0};
        Platform = World.Spawn("Platform");
        World.AddOrReplace<world::TransformComponent>(Platform, world::TransformComponent{.Position = Start});
        World.AddOrReplace<physics::RigidBodyComponent>(Platform).MotionKind = physics::BodyMotionKind::Kinematic;
        World.AddOrReplace<physics::ColliderComponent>(Platform).HalfExtentsM = PlatformHalfExtentsM;
        World.AddOrReplace<gameplay::KinematicMoverComponent>(Platform);
        Session.Step(2);
        Session.PlacePlayer(Start.Translated(core::DVec3{0.0, PlatformHalfExtentsM.y + 0.02, 0.0}), 0.0f);
        Session.Step(120);
        REQUIRE(Session.PlayerCharacter().IsGrounded);
    }

    void Move(const core::Vec3& OffsetM, f32 DurationSec) {
        world::World& World = Session.Engine.GetWorld();
        World.Get<gameplay::KinematicMoverComponent>(Platform).MoveDurationSec = DurationSec;
        World.SendRequest(gameplay::MoverMoveRequest{.Mover = World.MakeRef(Platform), .OffsetM = OffsetM});
    }

    // From the platform: what stands still on it does not change.
    [[nodiscard]] core::DVec3 BoneOnPlatform(HumanoidBoneId Bone) const {
        const world::World& World = Session.Engine.GetWorld();
        return test::ValueOf(Session.BoneWorldPosition(Bone))
            .OffsetFrom(World.Get<world::TransformComponent>(Platform).Position);
    }
};

}  // namespace

TEST_CASE(
    "Third Person Sample: a player standing on a lift keeps the feet on it and the body over them",
    "[third_person_sample][game_project][anim]"
) {
    for (const f32 RiseM : {3.0f, -3.0f}) {
        PlatformRide Ride;
        const f64 FootM = Ride.BoneOnPlatform(HumanoidBoneId::LeftFoot).y;
        const f64 HipsM = Ride.BoneOnPlatform(HumanoidBoneId::Hips).y;
        Ride.Move(core::Vec3{0.0f, RiseM, 0.0f}, 3.0f);
        f64 WorstFootM = 0.0;
        f64 WorstHipsM = 0.0;
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Ride.Session.Step(1);
            WorstFootM = std::max(WorstFootM, std::abs(Ride.BoneOnPlatform(HumanoidBoneId::LeftFoot).y - FootM));
            WorstHipsM = std::max(WorstHipsM, std::abs(Ride.BoneOnPlatform(HumanoidBoneId::Hips).y - HipsM));
        }
        INFO("lift moves " << RiseM << " m");
        CHECK(WorstFootM < 0.05);
        CHECK(WorstHipsM < 0.05);
    }
}

TEST_CASE(
    "Third Person Sample: a player carried by a platform stands still on it instead of walking",
    "[third_person_sample][game_project][anim]"
) {
    PlatformRide Ride;
    const f64 StartZ = Ride.Session.PlayerTransform().Position.Z;
    Ride.Move(core::Vec3{0.0f, 0.0f, -8.0f}, 4.0f);
    // The platform starts at full speed, so the player slips on it until the friction has brought it along.
    Ride.Session.Step(60);
    const core::DVec3 Foot = Ride.BoneOnPlatform(HumanoidBoneId::LeftFoot);
    f32 TopSpeedMps = 0.0f;
    f64 WorstSlideM = 0.0;
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        Ride.Session.Step(1);
        const auto& Input =
            Ride.Session.Engine.GetWorld().Get<anim::LocomotionInputRuntimeComponent>(Ride.Session.Player);
        TopSpeedMps = std::max(TopSpeedMps, Input.LocomotionSpeedMps);
        WorstSlideM = std::max(WorstSlideM, glm::length(Ride.BoneOnPlatform(HumanoidBoneId::LeftFoot) - Foot));
    }
    CHECK(Ride.Session.PlayerTransform().Position.Z < StartZ - 4.0);
    CHECK(TopSpeedMps < 0.1f);
    CHECK(WorstSlideM < 0.05);

    Ride.Session.StepWithStick(40, core::Vec2{0.0f, 1.0f}, false);
    CHECK(
        Ride.Session.Engine.GetWorld()
            .Get<anim::LocomotionInputRuntimeComponent>(Ride.Session.Player)
            .LocomotionSpeedMps > 1.0f
    );
}

}  // namespace plana
