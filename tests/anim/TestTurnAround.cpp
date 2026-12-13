#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <string>

#include "AnimationWriteKey.h"
#include "CharacterWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestConsoleSilence.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/TurnAround.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("Turn-around math: turn direction, turns past 180 degrees and foot distance", "[anim][turnaround]") {
    const f32 HalfPi = glm::half_pi<f32>();
    // Intent [x, z] in the character frame (forward -Z, right +X): a positive turn is a left turn.
    CHECK(anim::RemainingTurnRad(core::Vec2{0.0f, -1.0f}) == Catch::Approx(0.0f).margin(1e-6f));
    CHECK(anim::RemainingTurnRad(core::Vec2{-1.0f, 0.0f}) == Catch::Approx(HalfPi));
    CHECK(anim::RemainingTurnRad(core::Vec2{1.0f, 0.0f}) == Catch::Approx(-HalfPi));

    // A clip that turned 200 degrees left reads as 200, not as 160 right.
    const f32 Turned = glm::radians(200.0f);
    CHECK(anim::ContinuousTurnRad(Turned - glm::two_pi<f32>(), 0.0f, 1.0f) == Catch::Approx(Turned));
    CHECK(anim::ContinuousTurnRad(glm::two_pi<f32>() - Turned, 0.0f, -1.0f) == Catch::Approx(-Turned));

    anim::FootPoseFeature A{};
    anim::FootPoseFeature B{};
    CHECK(anim::FootPoseDistanceM(A, B) == 0.0f);
    B.PositionsM[0] = core::Vec3{0.3f, 0.0f, 0.0f};
    B.VelocitiesMps[1] = core::Vec3{0.0f, 0.0f, 4.0f};
    CHECK(anim::FootPoseDistanceM(A, B) == Catch::Approx(0.5f));
}

TEST_CASE("Turn-around settings are read and reject bad values", "[anim][turnaround]") {
    core::Json Root{{"turn_around", {{"clips", {"a"}}, {"run_clips", {"b", "c"}}, {"duration_sec", 0.4}}}};
    const auto With = [&Root](const core::Json& TurnAround) {
        core::Json Changed = Root;
        Changed.MergePatch(core::Json{{"turn_around", TurnAround}});
        return anim::ParseAnimationGraph(Changed);
    };
    const core::Result<anim::AnimationGraph> Graph = With({{"min_speed_mps", 1.5}});
    REQUIRE(Graph);
    const anim::TurnAroundDescription& Settings = Graph->TurnAround;
    CHECK(Settings.Clips.size() == 1);
    CHECK(Settings.RunClips.size() == 2);
    CHECK(Settings.DurationSec == Catch::Approx(0.4f));
    CHECK(Settings.MinSpeedMps == Catch::Approx(1.5f));
    CHECK_FALSE(With({{"duration_sec", 0.0}}));
    CHECK_FALSE(With({{"min_angle_deg", -1.0}}));
    CHECK_FALSE(With({{"entry_window_sec", 0.0}}));
    REQUIRE(With({{"cancel_angle_deg", 60.0}}));
    CHECK(With({{"cancel_angle_deg", 60.0}})->TurnAround.CancelAngleDeg.Value == Catch::Approx(60.0f));
}

#if defined(PLANA_TEST_CONTENT_DIR)

namespace {

constexpr f32 TickSec = 1.0f / 60.0f;

// The standard animation skeleton driven the way the character controller does: velocity and facing change at fixed
// rates.
struct MannequinDriver {
    core::JobSystem Jobs;
    platform::VirtualFileSystem Vfs;
    asset::AssetManager Assets;
    anim::AnimationEngine Animation;
    world::World World;
    world::EntityId Entity;
    f32 YawRad = 0.0f;
    f32 SpeedZMps = 0.0f;

    MannequinDriver() {
        Jobs.Initialize(2);
        REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
        REQUIRE(Assets.Initialize(Vfs, Jobs));
        Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
        anim::AnimationEngine::RegisterComponents(World);
        Entity = World.Spawn("Mannequin");
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
        Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
        Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/avatar");
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
            core::AnimationGraphPath(test::BlendSpaceGraph);
        World.AddOrReplace<anim::FootLockComponent>(Entity);
        World.AddOrReplace<anim::LocomotionLeanComponent>(Entity);
    }

    const anim::AnimatorRuntimeComponent& Step(f32 GoalSpeedZMps) {
        const f32 SpeedStep = 12.0f * TickSec;
        SpeedZMps += std::clamp(GoalSpeedZMps - SpeedZMps, -SpeedStep, SpeedStep);
        if (GoalSpeedZMps != 0.0f) {
            const f32 GoalYaw = GoalSpeedZMps > 0.0f ? 0.0f : glm::pi<f32>();
            const f32 TurnStep = glm::radians(540.0f) * TickSec;
            YawRad += std::clamp(GoalYaw - YawRad, -TurnStep, TurnStep);
        }
        auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        // SpeedZMps runs along yaw 0's forward (world -Z); a negative speed runs back toward +Z.
        Transform->Rotation = glm::angleAxis(YawRad, core::Axis::Up);
        Transform->Position = Transform->Position.Translated(core::Axis::Forward * (SpeedZMps * TickSec));
        const auto ToLocal = [&](f32 ForwardSpeed) {
            const core::Vec3 Local = glm::inverse(Transform->Rotation) * (core::Axis::Forward * ForwardSpeed);
            return core::Vec2{Local.x, Local.z};
        };
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Entity);
        Motion.LocalMoveVelocityMps = ToLocal(SpeedZMps);
        Motion.LocomotionSpeedMps = std::abs(SpeedZMps);
        Motion.LocalMoveInput = ToLocal(GoalSpeedZMps == 0.0f ? 0.0f : std::copysign(1.0f, GoalSpeedZMps));
        test::RunAnimationTick(Animation, World, Assets, Jobs, TickSec);
        return *World.TryGet<anim::AnimatorRuntimeComponent>(Entity);
    }

    core::Vec3 BoneModel(asset::HumanoidBoneId Bone) const {
        const i32 Joint = plana::anim::FindEntityAvatar(World, Entity)->FindJointIndex(Bone);
        REQUIRE(Joint >= 0);
        return core::Vec3{plana::anim::FindModelSpaceMatrices(World, Entity)[static_cast<usize>(Joint)][3]};
    }

    // World yaw of the pelvis, from the line between the hip joints.
    f32 PelvisYawRad() const {
        const core::Vec3 ToLeft =
            BoneModel(asset::HumanoidBoneId::LeftUpperLeg) - BoneModel(asset::HumanoidBoneId::RightUpperLeg);
        return YawRad + std::atan2(ToLeft.z, -ToLeft.x);  // Facing -Z, the left hip is on -X.
    }
};

}  // namespace

TEST_CASE(
    "Standard animation skeleton: reversing plays a turn-around and ends facing the new way",
    "[anim][turnaround][mannequin]"
) {
    const plana::test::ScopedConsoleSilence Quiet;
    for (const f32 SpeedMps : {1.6f, 4.0f}) {
        CAPTURE(SpeedMps);
        MannequinDriver Driver;
        for (i32 Tick = 0; Tick < 60; ++Tick) {
            REQUIRE_FALSE(Driver.Step(SpeedMps).TurnAround.Active);  // starting from rest is not a turn-around
        }
        const f32 DurationSec =
            Driver.Animation.GetAnimationGraphs().Get(test::BlendSpaceGraph)->TurnAround.DurationSec;
        REQUIRE(Driver.Step(-SpeedMps).TurnAround.Active);
        // The body turns behind the capsule, which is round after a third of a second.
        for (i32 Tick = 0; Tick < 10; ++Tick) {
            Driver.Step(-SpeedMps);
        }
        CHECK(std::abs(Driver.PelvisYawRad()) < Driver.YawRad);
        i32 ActiveTicks = 11;
        while (Driver.Step(-SpeedMps).TurnAround.Active && ActiveTicks < 120) {
            ++ActiveTicks;
        }
        CHECK(static_cast<f32>(ActiveTicks) * TickSec == Catch::Approx(DurationSec).margin(0.04f));
        for (i32 Tick = 0; Tick < 40; ++Tick) {
            REQUIRE_FALSE(Driver.Step(-SpeedMps).TurnAround.Active);
        }
        CHECK(std::cos(Driver.PelvisYawRad()) < -0.85f);
    }
}

TEST_CASE(
    "Standard animation skeleton: a turn-around ends when input changes or its clips go away",
    "[anim][turnaround][mannequin]"
) {
    const plana::test::ScopedConsoleSilence Quiet;
    MannequinDriver Driver;
    const auto StartTurn = [&Driver](f32 SpeedMps) {
        for (i32 Tick = 0; Tick < 60; ++Tick) {
            Driver.Step(SpeedMps);
        }
        return Driver.Step(-SpeedMps).TurnAround.Active;
    };
    REQUIRE(StartTurn(1.6f));
    CHECK_FALSE(Driver.Step(0.0f).TurnAround.Active);

    REQUIRE(StartTurn(1.6f));
    REQUIRE(
        test::LoadPatchedGraph(
            Driver.Animation.GetAnimationGraphs(),
            Driver.Vfs,
            test::BlendSpaceGraph,
            {{"turn_around", {{"clips", core::Json::MakeArray()}, {"run_clips", core::Json::MakeArray()}}}}
        )
    );
    CHECK_FALSE(Driver.Step(-1.6f).TurnAround.Active);

    // A crouching character turns on its walking steps.
    MannequinDriver Crouched;
    Crouched.World.AddOrReplace<anim::CrouchPoseComponent>(Crouched.Entity);
    Crouched.World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Crouched.Entity)
        .Crouching = true;
    for (i32 Tick = 0; Tick < 60; ++Tick) {
        Crouched.Step(1.6f);
    }
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        REQUIRE_FALSE(Crouched.Step(-1.6f).TurnAround.Active);
    }
}

TEST_CASE(
    "Standard animation skeleton: a state change does not apply the lean twice",
    "[anim][inertialization][mannequin]"
) {
    const plana::test::ScopedConsoleSilence Quiet;
    MannequinDriver Driver;
    // Accelerating hard: the spine leans into it.
    for (i32 Tick = 0; Tick < 18; ++Tick) {
        Driver.Step(4.0f);
    }
    REQUIRE(std::abs(Driver.World.TryGet<anim::AnimatorRuntimeComponent>(Driver.Entity)->Locomotion.LeanRad.y) > 0.05f);
    const core::Vec3 Before = Driver.BoneModel(asset::HumanoidBoneId::Head);
    Driver.World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Driver.Entity).Posture =
        anim::LocomotionAnimationState::Jumping;
    Driver.Step(4.0f);
    const core::Vec3 After = Driver.BoneModel(asset::HumanoidBoneId::Head);
    CHECK(glm::length(After - Before) < 0.02f);
}

TEST_CASE("Standard animation skeleton: a running jump leaves from the foot on the ground", "[anim][jump][mannequin]") {
    const plana::test::ScopedConsoleSilence Quiet;
    std::array<bool, 2> Chosen{};
    for (i32 ExtraTicks = 0; ExtraTicks < 48; ExtraTicks += 12) {
        MannequinDriver Driver;
        for (i32 Tick = 0; Tick < 60 + ExtraTicks; ++Tick) {
            Driver.Step(4.0f);
        }
        Driver.World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Driver.Entity).Posture =
            anim::LocomotionAnimationState::Jumping;
        const i32 Clip = Driver.Step(4.0f).StateMovingClip;
        REQUIRE(Clip >= 0);
        REQUIRE(Clip < 2);
        Chosen[static_cast<usize>(Clip)] = true;
    }
    CHECK(Chosen[0]);
    CHECK(Chosen[1]);

    // From a standstill the state's normal clip plays.
    MannequinDriver Standing;
    Standing.Step(0.0f);
    Standing.World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Standing.Entity).Posture =
        anim::LocomotionAnimationState::Jumping;
    CHECK(Standing.Step(0.0f).StateMovingClip == -1);
}

TEST_CASE(
    "Standard animation skeleton: walking off always starts with the step the standing feet can take",
    "[anim][mannequin]"
) {
    const plana::test::ScopedConsoleSilence Quiet;
    std::vector<f32> FirstPhases;
    for (const f32 StalePhase : {0.0f, 0.25f, 0.5f, 0.75f}) {
        MannequinDriver Driver;
        for (i32 Tick = 0; Tick < 10; ++Tick) {
            Driver.Step(0.0f);
        }
        Driver.World.TryGet<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Driver.Entity)->NormalizedPhase =
            StalePhase;
        Driver.Step(1.6f);
        FirstPhases.push_back(Driver.World.TryGet<anim::AnimatorRuntimeComponent>(Driver.Entity)->NormalizedPhase);
    }
    for (const f32 Phase : FirstPhases) {
        CHECK(Phase == Catch::Approx(FirstPhases.front()).margin(0.01));
    }
}

#endif
