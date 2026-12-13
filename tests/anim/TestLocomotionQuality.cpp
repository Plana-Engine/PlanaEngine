#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "AnimationWriteKey.h"
#include "CharacterWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/Inertialization.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Locomotion quality building blocks: springs and pose inertialization. These are pure functions, so the tests
// need no assets, GPU or Runtime.

namespace {

using namespace plana;

f32 RotationAngleBetween(const core::Quat& A, const core::Quat& B) {
    return glm::length(anim::QuatToScaledAngleAxis(A * glm::inverse(B)));
}

}  // namespace

TEST_CASE(
    "Critically damped spring decays monotonically and independently of the step size",
    "[anim][inertialization]"
) {
    const f32 HalfLifeSec = 0.1f;
    core::Vec3 Offset{1.0f, 0.0f, 0.0f};
    core::Vec3 Velocity{0.0f};
    f32 Previous = Offset.x;
    for (i32 Step = 0; Step < 60; ++Step) {
        anim::DecaySpring(Offset, Velocity, HalfLifeSec, 1.0f / 60.0f);
        CHECK(Offset.x <= Previous + 1e-6f);
        CHECK(Offset.x >= -1e-6f);
        Previous = Offset.x;
    }
    // One second is ten half-lives: practically gone.
    CHECK(std::abs(Offset.x) < 1e-3f);

    // The implicit spring is exact: one 0.5 s step equals thirty 1/60 s steps.
    core::Vec3 Coarse{1.0f, 0.0f, 0.0f};
    core::Vec3 CoarseVelocity{0.0f, 0.0f, 2.0f};
    core::Vec3 Fine = Coarse;
    core::Vec3 FineVelocity = CoarseVelocity;
    anim::DecaySpring(Coarse, CoarseVelocity, HalfLifeSec, 0.5f);
    for (i32 Step = 0; Step < 30; ++Step) {
        anim::DecaySpring(Fine, FineVelocity, HalfLifeSec, 0.5f / 30.0f);
    }
    CHECK(Coarse.x == Catch::Approx(Fine.x).margin(1e-5f));
    CHECK(Coarse.z == Catch::Approx(Fine.z).margin(1e-5f));

    // A zero or negative step changes nothing.
    core::Vec3 Held{0.3f, 0.2f, 0.1f};
    core::Vec3 HeldVelocity{1.0f, 1.0f, 1.0f};
    anim::DecaySpring(Held, HeldVelocity, HalfLifeSec, 0.0f);
    CHECK(Held.x == 0.3f);
    CHECK(HeldVelocity.y == 1.0f);

    core::Vec3 Value{0.0f};
    core::Vec3 ValueVelocity{0.0f};
    for (i32 Step = 0; Step < 120; ++Step) {
        anim::DampSpring(Value, ValueVelocity, core::Vec3{2.0f, -1.0f, 0.5f}, HalfLifeSec, 1.0f / 60.0f);
    }
    CHECK(Value.x == Catch::Approx(2.0f).margin(1e-3f));
    CHECK(Value.y == Catch::Approx(-1.0f).margin(1e-3f));
}

TEST_CASE("Scaled angle-axis round-trips quaternions the shortest way", "[anim][inertialization]") {
    const std::array<core::Quat, 4> Rotations = {
        core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        glm::angleAxis(0.3f, glm::normalize(core::Vec3{1.0f, 2.0f, 3.0f})),
        glm::angleAxis(3.0f, core::Vec3{0.0f, 1.0f, 0.0f}),
        glm::angleAxis(1e-6f, core::Vec3{0.0f, 0.0f, 1.0f}),
    };
    for (const core::Quat& Rotation : Rotations) {
        const core::Vec3 Axis = anim::QuatToScaledAngleAxis(Rotation);
        CHECK(glm::length(Axis) <= glm::pi<f32>() + 1e-4f);
        const core::Quat Back = anim::ScaledAngleAxisToQuat(Axis);
        CHECK(RotationAngleBetween(Back, Rotation) < 1e-4f);
        // -q is the same rotation and maps to the same vector.
        const core::Vec3 Negated = anim::QuatToScaledAngleAxis(-Rotation);
        CHECK(glm::length(Negated - Axis) < 1e-4f);
    }
    const core::Vec3 Angle = anim::QuatToScaledAngleAxis(glm::angleAxis(0.5f, core::Vec3{0.0f, 0.0f, 1.0f}));
    CHECK(Angle.z == Catch::Approx(0.5f).margin(1e-5f));
}

TEST_CASE("Pose inertialization starts at the shown pose and settles on the destination", "[anim][inertialization]") {
    const f32 DeltaSec = 1.0f / 60.0f;
    const f32 HalfLifeSec = 0.05f;

    std::vector<anim::JointLocalTransform> Previous(2);
    std::vector<anim::JointLocalTransform> Current(2);
    std::vector<anim::JointLocalTransform> Destination(2);
    Previous[0].Rotation = glm::angleAxis(0.38f, core::Vec3{1.0f, 0.0f, 0.0f});
    Current[0].Rotation = glm::angleAxis(0.40f, core::Vec3{1.0f, 0.0f, 0.0f});
    Destination[0].Rotation = glm::angleAxis(-0.6f, core::Vec3{1.0f, 0.0f, 0.0f});
    Previous[1].Translation = core::Vec3{0.0f, 0.99f, 0.0f};
    Current[1].Translation = core::Vec3{0.0f, 1.0f, 0.0f};
    Destination[1].Translation = core::Vec3{0.0f, 0.8f, 0.1f};

    anim::PoseInertializationState State;
    anim::BeginPoseInertialization(Current, Previous, Destination, DeltaSec, State);
    REQUIRE(State.Active);

    // Before any time passes, destination + offset is exactly the pose that was shown.
    std::vector<anim::JointLocalTransform> Shown = Destination;
    anim::ApplyPoseInertialization(State, Shown);
    CHECK(RotationAngleBetween(Shown[0].Rotation, Current[0].Rotation) < 1e-5f);
    CHECK(glm::length(Shown[1].Translation - Current[1].Translation) < 1e-6f);

    // The first tick keeps moving the way the old pose was moving (no velocity pop), then the offset fades.
    anim::StepPoseInertialization(State, HalfLifeSec, DeltaSec);
    Shown = Destination;
    anim::ApplyPoseInertialization(State, Shown);
    CHECK(Shown[1].Translation.y > Current[1].Translation.y - 0.05f);
    CHECK(RotationAngleBetween(Shown[0].Rotation, Current[0].Rotation) < 0.15f);

    for (i32 Step = 0; Step < 60 && State.Active; ++Step) {
        anim::StepPoseInertialization(State, HalfLifeSec, DeltaSec);
    }
    CHECK_FALSE(State.Active);
    Shown = Destination;
    anim::ApplyPoseInertialization(State, Shown);
    CHECK(RotationAngleBetween(Shown[0].Rotation, Destination[0].Rotation) < 1e-6f);

    // A second transition while one is fading starts from what is on screen.
    anim::BeginPoseInertialization(Current, Previous, Destination, DeltaSec, State);
    anim::StepPoseInertialization(State, HalfLifeSec, DeltaSec * 3.0f);
    std::vector<anim::JointLocalTransform> MidFade = Destination;
    anim::ApplyPoseInertialization(State, MidFade);
    anim::BeginPoseInertialization(MidFade, {}, Previous, DeltaSec, State);
    std::vector<anim::JointLocalTransform> Restarted = Previous;
    anim::ApplyPoseInertialization(State, Restarted);
    CHECK(RotationAngleBetween(Restarted[0].Rotation, MidFade[0].Rotation) < 1e-5f);

    // Mismatched sizes never apply.
    anim::PoseInertializationState Mismatched;
    anim::BeginPoseInertialization(Current, Previous, std::vector<anim::JointLocalTransform>(3), DeltaSec, Mismatched);
    CHECK_FALSE(Mismatched.Active);
}

TEST_CASE("Pose inertialization between two moving poses keeps the shown speed", "[anim][inertialization]") {
    const f32 DeltaSec = 1.0f / 60.0f;
    const f32 HalfLifeSec = 0.05f;
    const f32 SpeedMps = 0.6f;
    const f32 StepM = SpeedMps * DeltaSec;

    // The shown clip and the clip jumped to both move one joint forward at the same speed, through the same spot.
    std::vector<anim::JointLocalTransform> Previous(1);
    std::vector<anim::JointLocalTransform> Current(1);
    std::vector<anim::JointLocalTransform> DestinationPrevious(1);
    std::vector<anim::JointLocalTransform> Destination(1);
    Previous[0].Translation = core::Vec3{0.0f, 0.0f, -StepM};
    Current[0].Translation = core::Vec3{0.0f};
    DestinationPrevious[0].Translation = core::Vec3{0.0f};
    Destination[0].Translation = core::Vec3{0.0f, 0.0f, StepM};

    // How far the shown joint moves on the jump tick and on the tick after it.
    const auto StepsM = [&](std::span<const anim::JointLocalTransform> DestinationPreviousPose) {
        anim::PoseInertializationState State;
        anim::BeginPoseInertialization(Current, Previous, Destination, DeltaSec, State, DestinationPreviousPose);
        std::vector<anim::JointLocalTransform> Shown = Destination;
        anim::StepPoseInertialization(State, HalfLifeSec, DeltaSec);
        anim::ApplyPoseInertialization(State, Shown);
        const f32 JumpTickZ = Shown[0].Translation.z;
        Shown = Destination;
        Shown[0].Translation.z += StepM;
        anim::StepPoseInertialization(State, HalfLifeSec, DeltaSec);
        anim::ApplyPoseInertialization(State, Shown);
        return core::Vec2{JumpTickZ - Current[0].Translation.z, Shown[0].Translation.z - JumpTickZ};
    };
    // Taken against the destination as it was when the old pose was shown, both ticks move at the shown speed.
    const core::Vec2 Kept = StepsM(DestinationPrevious);
    CHECK(Kept.x == Catch::Approx(StepM).margin(StepM * 0.01f));
    CHECK(Kept.y == Catch::Approx(StepM).margin(StepM * 0.01f));
    // Without it the destination's own motion comes on top of the shown motion: a jolt after the jump.
    CHECK(StepsM({}).y > StepM * 1.25f);
}

TEST_CASE("Pose inertialization can fade each joint with its own half-life", "[anim][inertialization]") {
    const f32 DeltaSec = 1.0f / 60.0f;
    std::vector<anim::JointLocalTransform> Current(2);
    std::vector<anim::JointLocalTransform> Destination(2);
    for (anim::JointLocalTransform& Joint : Current) {
        Joint.Translation = core::Vec3{0.1f, 0.0f, 0.0f};
    }
    anim::PoseInertializationState State;
    anim::BeginPoseInertialization(Current, {}, Destination, DeltaSec, State);
    const std::vector<f32> JointHalfLifeSec{0.05f, 0.25f};
    for (i32 Tick = 0; Tick < 15; ++Tick) {
        anim::StepPoseInertialization(State, JointHalfLifeSec, 0.05f, DeltaSec);
    }
    // After 0.25 s the short half-life has nearly closed the gap; the long one still shows most of it.
    CHECK(State.TranslationOffsets[0].x < 0.01f);
    CHECK(State.TranslationOffsets[1].x > 0.05f);
    // A list sized for another skeleton falls back to the shared half-life.
    anim::PoseInertializationState Shared;
    anim::BeginPoseInertialization(Current, {}, Destination, DeltaSec, Shared);
    for (i32 Tick = 0; Tick < 15; ++Tick) {
        anim::StepPoseInertialization(Shared, std::vector<f32>{0.25f}, 0.05f, DeltaSec);
    }
    CHECK(Shared.TranslationOffsets[1].x < 0.01f);
}

namespace {

// Hips, spine, chest and two legs (ankles 10 cm above the origin, knees bent forward).
asset::SkeletonAssetData MakeLegSkeleton() {
    asset::SkeletonAssetData Skeleton;
    const auto AddJoint = [&Skeleton](const char* Name, i32 Parent, core::Vec3 Translation) {
        asset::SkeletonJointDescription Joint;
        Joint.Name = Name;
        Joint.ParentIndex = Parent;
        Joint.BindTranslation = Translation;
        Skeleton.Joints.push_back(Joint);
    };
    AddJoint("Hips", -1, core::Vec3{0.0f, 0.95f, 0.0f});
    AddJoint("Spine", 0, core::Vec3{0.0f, 0.12f, 0.0f});
    AddJoint("Chest", 1, core::Vec3{0.0f, 0.2f, 0.0f});
    // Facing -Z with the left leg on -X (core::Axis); the knees bend forward.
    AddJoint("LeftThigh", 0, core::Vec3{-0.1f, -0.05f, 0.0f});
    AddJoint("LeftCalf", 3, core::Vec3{0.0f, -0.4f, -0.08f});
    AddJoint("LeftFoot", 4, core::Vec3{0.0f, -0.4f, 0.08f});
    AddJoint("RightThigh", 0, core::Vec3{0.1f, -0.05f, 0.0f});
    AddJoint("RightCalf", 6, core::Vec3{0.0f, -0.4f, -0.08f});
    AddJoint("RightFoot", 7, core::Vec3{0.0f, -0.4f, 0.08f});
    return Skeleton;
}

// The leg skeleton with a ball joint on each foot: 7 cm below and 13 cm ahead of the ankle, 3 cm above the origin.
asset::SkeletonAssetData MakeLegSkeletonWithToes() {
    asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    for (const i32 Foot : {5, 8}) {
        asset::SkeletonJointDescription Joint;
        Joint.Name = Foot == 5 ? "LeftToes" : "RightToes";
        Joint.ParentIndex = Foot;
        Joint.BindTranslation = core::Vec3{0.0f, -0.07f, -0.13f};
        Skeleton.Joints.push_back(Joint);
    }
    return Skeleton;
}

anim::LocomotionJointIndices LegJoints() {
    return anim::LocomotionJointIndices{
        .Hips = 0,
        .Spine = 1,
        .Chest = 2,
        .LeftThigh = 3,
        .LeftCalf = 4,
        .LeftFoot = 5,
        .RightThigh = 6,
        .RightCalf = 7,
        .RightFoot = 8,
    };
}

anim::LocomotionJointIndices LegJointsWithToes() {
    anim::LocomotionJointIndices Joints = LegJoints();
    Joints.LeftToes = 9;
    Joints.RightToes = 10;
    return Joints;
}

std::vector<anim::JointLocalTransform> BindPose(const asset::SkeletonAssetData& Skeleton) {
    std::vector<anim::JointLocalTransform> Pose(Skeleton.Joints.size());
    for (usize Index = 0; Index < Skeleton.Joints.size(); ++Index) {
        Pose[Index].Translation = Skeleton.Joints[Index].BindTranslation;
        Pose[Index].Rotation = Skeleton.Joints[Index].BindRotation;
    }
    return Pose;
}

core::Vec3 ModelPosition(const std::vector<core::Mat4>& Matrices, usize Joint) {
    return core::Vec3{Matrices[Joint][3]};
}

}  // namespace

TEST_CASE("Foot lock pins a sliding planted foot and springs it back after lift-off", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::LocomotionJointIndices Joints = LegJoints();
    const anim::FootLockComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;

    // The character walks forward at 1 m/s while the clip pushes the body back at 0.9 m/s: the planted feet slide
    // forward at 0.1 m/s in the world.
    f64 LockedFootZ = 0.0;
    for (i32 Tick = 0; Tick < 20; ++Tick) {
        const f32 TimeSec = static_cast<f32>(Tick) * DeltaSec;
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.z = (0.9f * TimeSec) - 0.15f;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{
            .EntityWorldPosition = core::WorldPosition64{0.0, 0.0, static_cast<f64>(-1.0f * TimeSec)},
            .DeltaSec = DeltaSec,
        };
        anim::ApplyFootLock(Skeleton, Joints, Settings, Frame, State, Pose, Model, Skinning, Visit);
        const f64 FootWorldZ = Frame.EntityWorldPosition.Z + static_cast<f64>(ModelPosition(Model, 5).z);
        if (Tick == 1) {
            REQUIRE(State.LeftFoot.Locked);
            LockedFootZ = FootWorldZ;
        } else if (Tick > 1) {
            CHECK(State.LeftFoot.Locked);
            CHECK(std::abs(FootWorldZ - LockedFootZ) < 2e-3);
        }
    }

    // Lift-off: the clip raises the body 0.2 m, so the ankle leaves the contact height and the lock releases. The
    // foot starts where it was pinned and converges on the clip's foot.
    const f32 LiftTimeSec = 20.0f * DeltaSec;
    f32 GapAfterRelease = 0.0f;
    for (i32 Tick = 0; Tick < 40; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.y += 0.2f;
        Pose[0].Translation.z = (0.9f * LiftTimeSec) - 0.15f;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const core::Vec3 ClipFoot = ModelPosition(Model, 5);
        const anim::LocomotionFrameInfo Frame{
            .EntityWorldPosition = core::WorldPosition64{0.0, 0.0, static_cast<f64>(-LiftTimeSec)},
            .DeltaSec = DeltaSec,
        };
        anim::ApplyFootLock(Skeleton, Joints, Settings, Frame, State, Pose, Model, Skinning, Visit);
        CHECK_FALSE(State.LeftFoot.Locked);
        const f32 Gap = glm::length(ModelPosition(Model, 5) - ClipFoot);
        if (Tick == 0) {
            GapAfterRelease = Gap;
            CHECK(Gap > 0.01f);
        }
    }
    std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
    Pose[0].Translation.y += 0.2f;
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
    CHECK(glm::length(State.LeftFoot.ReleaseOffsetM) < GapAfterRelease * 0.01f);

    // Airborne (not grounded) feet never lock.
    anim::LocomotionAdjustmentState Airborne;
    for (i32 Tick = 0; Tick < 5; ++Tick) {
        std::vector<anim::JointLocalTransform> StillPose = BindPose(Skeleton);
        anim::ComputeModelAndSkinningMatrices(Skeleton, StillPose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec, .Grounded = false};
        anim::ApplyFootLock(Skeleton, Joints, Settings, Frame, Airborne, StillPose, Model, Skinning, Visit);
    }
    CHECK_FALSE(Airborne.LeftFoot.Locked);
}

TEST_CASE("A foot that just landed keeps a minimum stance across a motion matching jump", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::LocomotionJointIndices Joints = LegJoints();
    const anim::FootLockComponent Settings{};
    const f32 DeltaSec = 1.0f / 60.0f;
    // Plants the feet for two ticks, then the clip lifts the body (the feet leave the floor); with Jumped, motion
    // matching jumps to that lifted pose on the same tick. Returns how many lifted ticks the left foot stays pinned
    // and how far it moves over the floor meanwhile.
    const auto PinnedTicks = [&](bool Jumped) {
        anim::LocomotionAdjustmentState State;
        std::vector<core::Mat4> Model;
        std::vector<core::Mat4> Skinning;
        std::vector<u8> Visit;
        i32 Pinned = 0;
        f32 DriftM = 0.0f;
        core::Vec3 PinnedFoot{0.0f};
        for (i32 Tick = 0; Tick < 20; ++Tick) {
            const bool Lifted = Tick >= 2;
            std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
            if (Lifted) {
                Pose[0].Translation.y += 0.2f;
                Pose[0].Translation.z -= 0.02f * static_cast<f32>(Tick - 1);
            }
            anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
            const anim::LocomotionFrameInfo Frame{
                .DeltaSec = DeltaSec,
                .PoseJumpCount = Jumped && Lifted ? 1u : 0u,
            };
            anim::ApplyFootLock(Skeleton, Joints, Settings, Frame, State, Pose, Model, Skinning, Visit);
            const core::Vec3 Foot = ModelPosition(Model, 5);
            if (Tick == 1) {
                REQUIRE(State.LeftFoot.Locked);
                PinnedFoot = Foot;
            } else if (Lifted && State.LeftFoot.Locked) {
                ++Pinned;
                DriftM = std::max(DriftM, std::hypot(Foot.x - PinnedFoot.x, Foot.z - PinnedFoot.z));
            }
        }
        return std::pair{Pinned, DriftM};
    };
    // Without a jump the clip lifting the foot releases it at once.
    CHECK(PinnedTicks(false).first == 0);
    // After a jump the foot stays where it landed for about 0.1 s before it may swing, instead of being dragged off.
    const auto [Pinned, DriftM] = PinnedTicks(true);
    CHECK(Pinned >= 4);
    CHECK(Pinned <= 6);
    CHECK(DriftM < 2e-3f);
}

TEST_CASE(
    "A long-planted foot holds across a motion matching jump only while the other foot stands",
    "[anim][footlock]"
) {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::LocomotionJointIndices Joints = LegJoints();
    const anim::FootLockComponent Settings{};
    const f32 DeltaSec = 1.0f / 60.0f;
    // Both feet stand for 20 ticks (well past a stance), then the clip lifts the left foot and moves it slowly ahead;
    // with Jumped, motion matching jumps to that pose on the same tick. With RightSwinging the right foot is already
    // in the air by then. Returns how many lifted ticks the left foot stays pinned.
    const auto PinnedTicks = [&](bool Jumped, bool RightSwinging) {
        anim::LocomotionAdjustmentState State;
        std::vector<core::Mat4> Model;
        std::vector<core::Mat4> Skinning;
        std::vector<u8> Visit;
        i32 Pinned = 0;
        for (i32 Tick = 0; Tick < 40; ++Tick) {
            const bool Lifted = Tick >= 20;
            std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
            if (Lifted) {
                Pose[3].Translation.y += 0.2f;
                Pose[3].Translation.z -= 0.005f * static_cast<f32>(Tick - 19);
            }
            if (RightSwinging && Tick >= 15) {
                Pose[6].Translation.y += 0.2f;
            }
            anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
            const anim::LocomotionFrameInfo Frame{
                .DeltaSec = DeltaSec,
                .PoseJumpCount = Jumped && Lifted ? 1u : 0u,
            };
            anim::ApplyFootLock(Skeleton, Joints, Settings, Frame, State, Pose, Model, Skinning, Visit);
            if (Tick == 19) {
                REQUIRE(State.LeftFoot.Locked);
                REQUIRE(State.RightFoot.Locked != RightSwinging);
            } else if (Lifted && State.LeftFoot.Locked) {
                ++Pinned;
            }
        }
        return Pinned;
    };
    // Without a jump the clip lifting the foot releases it at once.
    CHECK(PinnedTicks(false, false) == 0);
    // After a jump to a frame whose foot already swings, the foot stays about 0.1 s instead of being dragged off.
    const i32 Held = PinnedTicks(true, false);
    CHECK(Held >= 4);
    CHECK(Held <= 7);
    // A jump to a frame with both feet in the air does not hold a foot planted long ago: it would only hover.
    CHECK(PinnedTicks(true, true) == 0);
}

TEST_CASE("A released foot speeds up into the swing instead of jumping to its speed", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{.SwingClearanceM = 0.0f};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;
    const f32 SwingStepM = 3.0f * DeltaSec;

    // The clip's feet stand still for ten ticks, then move forward at 3 m/s.
    std::vector<f32> FootZ;
    for (i32 Tick = 0; Tick < 14; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.z = -SwingStepM * static_cast<f32>(std::max(0, Tick - 9));
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        CHECK(State.LeftFoot.Locked == (Tick >= 1 && Tick <= 9));
        FootZ.push_back(ModelPosition(Model, 5).z);
    }
    for (usize Index = 10; Index < FootZ.size(); ++Index) {
        // Forward is -Z.
        const f32 Step = FootZ[Index - 1] - FootZ[Index];
        const f32 PreviousStep = FootZ[Index - 2] - FootZ[Index - 1];
        CHECK(Step > 0.0f);
        CHECK(Step - PreviousStep < 0.6f * SwingStepM);
    }
}

TEST_CASE("A wide stance left by a stop closes one step at a time", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{};
    anim::LocomotionAdjustmentState State;
    State.HasPreviousVelocity = true;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;

    // The feet are pinned 12 cm ahead of where the standing pose wants them.
    f32 HighestLeftM = 0.0f;
    f32 StandingAnkleM = 0.0f;
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.z = Tick < 3 ? -0.12f : std::min(0.12f, 0.01f * static_cast<f32>(Tick - 2)) - 0.12f;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        StandingAnkleM = ModelPosition(Model, 5).y;
        const anim::LocomotionFrameInfo Frame{.DeltaSec = 1.0f / 60.0f};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        CHECK_FALSE((State.LeftFoot.Settling && State.RightFoot.Settling));
        HighestLeftM = std::max(HighestLeftM, ModelPosition(Model, 5).y - StandingAnkleM);
    }
    CHECK(State.LeftFoot.Locked);
    CHECK(State.RightFoot.Locked);
    CHECK(std::abs(ModelPosition(Model, 5).z) < 0.02f);
    CHECK(std::abs(ModelPosition(Model, 8).z) < 0.02f);
    // A step, not a shuffle: the foot clears the floor.
    CHECK(HighestLeftM > 0.03f);
}

TEST_CASE("A settling step starts and lands without a jolt", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{};
    anim::LocomotionAdjustmentState State;
    State.HasPreviousVelocity = true;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;

    // Pinned 12 cm ahead of the standing pose, which the clip holds still.
    std::array<core::Vec3, 3> Ankles{};
    f32 MaxAccelerationMps2 = 0.0f;
    bool Stepped = false;
    for (i32 Tick = 0; Tick < 90; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.z = Tick < 3 ? -0.12f : 0.0f;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        Stepped = Stepped || State.LeftFoot.Settling || State.RightFoot.Settling;
        Ankles = {Ankles[1], Ankles[2], ModelPosition(Model, 5)};
        if (Tick >= 5) {
            const core::Vec3 Acceleration = (Ankles[2] - (2.0f * Ankles[1]) + Ankles[0]) / (DeltaSec * DeltaSec);
            MaxAccelerationMps2 = std::max(MaxAccelerationMps2, glm::length(Acceleration));
        }
    }
    REQUIRE(Stepped);
    CHECK(State.LeftFoot.Locked);
    CHECK(std::abs(ModelPosition(Model, 5).z) < 0.01f);
    // A spring that starts from rest jumps to its full acceleration; the step eases in and out.
    CHECK(MaxAccelerationMps2 < 35.0f);
}

TEST_CASE("A foot pinned while the body stands is set flat on its ball", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeletonWithToes();
    // No settling step: this test watches the pinned feet.
    const anim::FootLockComponent Settings{.SettleStepDistanceM = 0.0f};
    anim::LocomotionAdjustmentState State;
    State.HasPreviousVelocity = true;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;

    // The clip lands the feet flat, then tips them toes up (a stop blended in late), with the balls still low.
    core::Vec3 PlantedBall{0.0f};
    for (i32 Tick = 0; Tick < 40; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        const f32 TipRad = -0.3f * std::clamp(static_cast<f32>(Tick - 5) / 10.0f, 0.0f, 1.0f);
        Pose[0].Translation.y -= 0.03f;
        Pose[5].Rotation = glm::angleAxis(TipRad, -core::Axis::Right);
        Pose[8].Rotation = Pose[5].Rotation;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec};
        anim::ApplyFootLock(Skeleton, LegJointsWithToes(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        if (Tick == 2) {
            PlantedBall = ModelPosition(Model, 9);
        }
    }
    REQUIRE(State.LeftFoot.Locked);
    const core::Vec3 AnkleToBall = ModelPosition(Model, 9) - ModelPosition(Model, 5);
    const f32 PitchRad = std::atan2(AnkleToBall.y, std::hypot(AnkleToBall.x, AnkleToBall.z));
    CHECK(PitchRad == Catch::Approx(std::atan2(-0.07f, 0.13f)).margin(0.02));
    CHECK(glm::distance(ModelPosition(Model, 9), PlantedBall) < 0.005f);
}

TEST_CASE("A foot caught moving as the body stops slows into its pin", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{.SettleStepDistanceM = 0.0f};
    anim::LocomotionAdjustmentState State;
    State.HasPreviousVelocity = true;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;

    // The clip slides the feet along the floor at 1.5 m/s, too fast to plant, until the body stands at tick 10 (the
    // clip stops with it).
    std::vector<f32> AnkleZ;
    i32 LockTick = -1;
    for (i32 Tick = 0; Tick < 20; ++Tick) {
        State.PreviousVelocityMps = core::Vec3{0.0f, 0.0f, Tick < 10 ? -1.5f : 0.0f};
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.z = -1.5f * DeltaSec * static_cast<f32>(std::min(Tick, 9));
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        AnkleZ.push_back(ModelPosition(Model, 5).z);
        if (LockTick < 0 && State.LeftFoot.Locked) {
            LockTick = Tick;
        }
    }
    REQUIRE(LockTick == 10);
    // It keeps most of its speed on the tick it is caught, then comes to rest.
    CHECK(AnkleZ[9] - AnkleZ[10] > 0.5f * (AnkleZ[8] - AnkleZ[9]));
    CHECK(std::abs(AnkleZ[19] - AnkleZ[18]) < 1e-3f);
}

TEST_CASE("The hips sink so the legs reach feet pinned while the body stands", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeletonWithToes();
    const anim::FootLockComponent Settings{.SettleStepDistanceM = 0.0f};
    anim::LocomotionAdjustmentState State;
    State.HasPreviousVelocity = true;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;

    // The feet plant with the knees bent, then the clip stands up and moves the body 25 cm ahead of them: the straight
    // leg would leave the pinned feet hanging.
    f32 PlantedAnkleM = 0.0f;
    for (i32 Tick = 0; Tick < 60; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        const f32 Progress = std::clamp(static_cast<f32>(Tick - 5) / 15.0f, 0.0f, 1.0f);
        Pose[0].Translation.y -= 0.03f * (1.0f - Progress);
        Pose[0].Translation.z -= 0.25f * Progress;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec};
        anim::ApplyFootLock(Skeleton, LegJointsWithToes(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        if (Tick == 2) {
            PlantedAnkleM = ModelPosition(Model, 5).y;
        }
    }
    REQUIRE(State.LeftFoot.Locked);
    REQUIRE(State.RightFoot.Locked);
    CHECK(State.PinnedHipsDropM > 0.01f);
    CHECK(ModelPosition(Model, 5).y == Catch::Approx(PlantedAnkleM).margin(0.005));
    CHECK(ModelPosition(Model, 8).y == Catch::Approx(PlantedAnkleM).margin(0.005));
}

TEST_CASE("A released foot catching up with the clip lifts off the floor", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    // The test leg has no toes and its ankle rests 10 cm up: a high clearance makes the swing lift show.
    const anim::FootLockComponent Settings{.SwingClearanceM = 0.2f};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;

    // The clip's feet glide forward along the floor at 1.2 m/s, slow enough to stay pinned until the pin is too far
    // behind. The released foot then catches up faster than the clip's foot moves, and that is a step, not a drag.
    f32 HighestLeftM = 0.0f;
    bool Released = false;
    for (i32 Tick = 0; Tick < 40; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.z = -1.2f * DeltaSec * static_cast<f32>(std::max(0, Tick - 5));
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const f32 AnimatedAnkleM = ModelPosition(Model, 5).y;
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        Released = Released || (Tick > 5 && !State.LeftFoot.Locked);
        if (Released) {
            HighestLeftM = std::max(HighestLeftM, ModelPosition(Model, 5).y - AnimatedAnkleM);
        }
    }
    REQUIRE(Released);
    CHECK(HighestLeftM > 0.02f);
}

TEST_CASE("Foot lock raises a low foot that moves fast over the ground", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    anim::FootLockComponent Settings{};
    Settings.SwingClearanceM = 0.16f;  // The test rig's ankles are 10 cm above the origin.
    const f32 DeltaSec = 1.0f / 60.0f;
    const auto FootHeightAt = [&](f32 SpeedMps) {
        anim::LocomotionAdjustmentState State;
        std::vector<core::Mat4> Model;
        std::vector<core::Mat4> Skinning;
        std::vector<u8> Visit;
        for (i32 Tick = 0; Tick < 30; ++Tick) {
            std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
            anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
            const anim::LocomotionFrameInfo Frame{
                .EntityWorldPosition = core::WorldPosition64{0.0, 0.0, static_cast<f64>(-SpeedMps * DeltaSec) * Tick},
                .DeltaSec = DeltaSec,
            };
            anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        }
        return ModelPosition(Model, 5).y;
    };
    CHECK(FootHeightAt(0.0f) == Catch::Approx(0.1f).margin(0.002f));
    CHECK(FootHeightAt(4.0f) == Catch::Approx(Settings.SwingClearanceM).margin(0.005f));
}

TEST_CASE("A fast foot that sinks toward the ground is lifted before it scrapes", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    anim::FootLockComponent Settings{};
    Settings.SwingClearanceM = 0.16f;  // The test rig's ankles are 10 cm above the origin.
    const f32 DeltaSec = 1.0f / 60.0f;
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    f32 LowestM = 1.0f;
    for (i32 Tick = 0; Tick < 12; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.y += std::max(0.0f, 0.3f - (0.05f * static_cast<f32>(Tick)));
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{
            .EntityWorldPosition = core::WorldPosition64{0.0, 0.0, static_cast<f64>(-10.0f * DeltaSec) * Tick},
            .DeltaSec = DeltaSec,
        };
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        LowestM = std::min(LowestM, ModelPosition(Model, 5).y);
    }
    CHECK(LowestM > 0.13f);
}

TEST_CASE("A pose that pushes a planted foot through the floor is raised back onto it", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.y -= 0.13f;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = 1.0f / 60.0f};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
    }
    CHECK(ModelPosition(Model, 5).y == Catch::Approx(0.0f).margin(0.002f));
}

TEST_CASE("A fast foot swept through the floor is out of it on the first tick", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;
    // The clip swings the feet at 12 m/s (a pivot); for three ticks it sweeps them 5 cm under the floor.
    for (i32 Tick = 0; Tick < 12; ++Tick) {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.z = -12.0f * DeltaSec * static_cast<f32>(Tick);
        const bool Under = Tick >= 8 && Tick < 11;
        Pose[0].Translation.y -= Under ? 0.15f : 0.0f;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        if (Under) {
            CHECK(ModelPosition(Model, 5).y > 0.0f);
        }
    }
}

TEST_CASE("A pinned foot stays on the tread it was planted on while the character steps up", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;
    // Knees bent, hips lowered so the ankles stay at their bind height: the leg can reach the lagging lower foot.
    const auto BentPose = [&Skeleton]() {
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        constexpr f32 BendRad = 0.45f;  // About +X: the knees bend forward (-Z).
        for (const usize Thigh : {usize{3}, usize{6}}) {
            Pose[Thigh].Rotation = glm::angleAxis(BendRad, core::Vec3{1.0f, 0.0f, 0.0f});
            Pose[Thigh + 1].Rotation = glm::angleAxis(-2.0f * BendRad, core::Vec3{1.0f, 0.0f, 0.0f});
            Pose[Thigh + 2].Rotation = glm::angleAxis(BendRad, core::Vec3{1.0f, 0.0f, 0.0f});
        }
        return Pose;
    };
    std::vector<core::Mat4> BindModel;
    anim::ComputeModelAndSkinningMatrices(Skeleton, BindPose(Skeleton), BindModel, Skinning, Visit);
    anim::ComputeModelAndSkinningMatrices(Skeleton, BentPose(), Model, Skinning, Visit);
    const f32 CrouchM = ModelPosition(BindModel, 5).y - ModelPosition(Model, 5).y;
    std::optional<f64> PlantedAnkleY;
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        // From tick 10 the capsule climbs a 0.2 m step over 10 ticks. The ground under the planted foot is then below
        // the character origin, and foot placement (here: the pose) lowers the foot by as much as it has seen so far,
        // a little behind the capsule.
        const f32 RiseM = 0.2f * std::clamp(static_cast<f32>(Tick - 10) / 10.0f, 0.0f, 1.0f);
        const f32 SeenM = 0.2f * std::clamp(static_cast<f32>(Tick - 12) / 10.0f, 0.0f, 1.0f);
        std::vector<anim::JointLocalTransform> Pose = BentPose();
        Pose[0].Translation.y += CrouchM - SeenM;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        anim::LocomotionFrameInfo Frame{
            .EntityWorldPosition = core::WorldPosition64{0.0, static_cast<f64>(RiseM), 0.0},
            .DeltaSec = DeltaSec,
        };
        Frame.FootFloorM = {-SeenM, -SeenM};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
        if (Tick == 0) {
            continue;  // The first tick has no speed yet.
        }
        REQUIRE(State.LeftFoot.Locked);
        const f64 AnkleWorldY = static_cast<f64>(RiseM) + static_cast<f64>(ModelPosition(Model, 5).y);
        if (!PlantedAnkleY.has_value()) {
            PlantedAnkleY = AnkleWorldY;
        }
        CHECK(AnkleWorldY == Catch::Approx(*PlantedAnkleY).margin(2e-3));
    }
}

TEST_CASE("A foot standing on a tread above the character origin is planted", "[anim][footlock]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::FootLockComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    for (i32 Tick = 0; Tick < 3; ++Tick) {
        // Foot placement has raised the foot onto a 0.2 m tread: far above the contact height over the origin, but
        // resting on its own ground.
        std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
        Pose[0].Translation.y += 0.2f;
        anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        anim::LocomotionFrameInfo Frame{.DeltaSec = 1.0f / 60.0f};
        Frame.FootFloorM = {0.2f, 0.2f};
        anim::ApplyFootLock(Skeleton, LegJoints(), Settings, Frame, State, Pose, Model, Skinning, Visit);
    }
    CHECK(State.LeftFoot.Locked);
    CHECK(State.RightFoot.Locked);
    // Nothing lifts it: it is not below its ground.
    CHECK(State.LeftFoot.LiftM < 1e-4f);
}

TEST_CASE("Landing absorption sinks the hips with the feet planted and recovers", "[anim][landing]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::LandingAbsorptionComponent Settings{};
    const f32 DeltaSec = 1.0f / 60.0f;

    // Falls at FallSpeedMps for a few ticks, lands with PlanarSpeedMps, and reports the deepest hips drop.
    const auto DeepestDrop = [&](f32 FallSpeedMps, f32 PlanarSpeedMps) {
        anim::LocomotionAdjustmentState State;
        std::vector<core::Mat4> Model;
        std::vector<core::Mat4> Skinning;
        std::vector<u8> Visit;
        f32 Deepest = 0.0f;
        for (i32 Tick = 0; Tick < 120; ++Tick) {
            const bool Grounded = Tick >= 5;
            std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
            anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
            const core::Vec3 BindHips = ModelPosition(Model, 0);
            const core::Vec3 BindFoot = ModelPosition(Model, 5);
            const anim::LocomotionFrameInfo Frame{.DeltaSec = DeltaSec, .Grounded = Grounded};
            const core::Vec3 Velocity{0.0f, Grounded ? 0.0f : -FallSpeedMps, -PlanarSpeedMps};
            anim::ApplyLandingAbsorption(
                Skeleton,
                LegJoints(),
                Settings,
                Frame,
                Velocity,
                State,
                Pose,
                Model,
                Skinning,
                Visit
            );
            const f32 Drop = BindHips.y - ModelPosition(Model, 0).y;
            Deepest = std::max(Deepest, Drop);
            CHECK(glm::length(ModelPosition(Model, 5) - BindFoot) < 2e-3f);
            if (!Grounded || Tick == 119) {
                CHECK(std::abs(Drop) < 1e-3f);
            }
        }
        return Deepest;
    };
    const f32 Standing = DeepestDrop(4.0f, 0.0f);
    CHECK(Standing > 0.08f);
    CHECK(DeepestDrop(4.0f, 4.0f) == Catch::Approx(Standing * Settings.RunningScale).margin(0.005f));
    // A hard fall bends the knees just as far at a run.
    CHECK(DeepestDrop(9.0f, 4.0f) == Catch::Approx(DeepestDrop(9.0f, 0.0f)).margin(0.005f));
    CHECK(DeepestDrop(40.0f, 0.0f) <= Settings.MaxDropM + 1e-3f);
    CHECK(DeepestDrop(0.0f, 0.0f) < 1e-3f);
}

TEST_CASE("Lean tilts the chest into the acceleration and stays within the limit", "[anim][lean]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::LocomotionLeanComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const f32 DeltaSec = 1.0f / 60.0f;

    // Accelerate at 20 m/s^2 toward the character's right (+X): far past the lean limit.
    std::vector<anim::JointLocalTransform> Pose;
    for (i32 Tick = 0; Tick < 90; ++Tick) {
        const f64 TimeSec = static_cast<f64>(Tick) * static_cast<f64>(DeltaSec);
        const anim::LocomotionFrameInfo Frame{
            .EntityWorldPosition = core::WorldPosition64{0.5 * 20.0 * TimeSec * TimeSec, 0.0, 0.0},
            .DeltaSec = DeltaSec,
        };
        core::Vec3 Velocity{0.0f};
        core::Vec3 Acceleration{0.0f};
        anim::TrackLocomotionVelocity(Frame, State, Velocity, Acceleration);
        Pose = BindPose(Skeleton);
        anim::ApplyLocomotionLean(Skeleton, LegJoints(), Settings, Frame, Velocity, Acceleration, State, Pose);
    }
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
    const core::Vec3 ChestUp = glm::normalize(core::Vec3{Model[2][1]});
    CHECK(ChestUp.x > 0.05f);
    const f32 LeanDeg = glm::degrees(std::acos(std::clamp(ChestUp.y, -1.0f, 1.0f)));
    CHECK(LeanDeg <= Settings.MaxLeanDeg.Value + 0.1f);
    CHECK(LeanDeg > Settings.MaxLeanDeg.Value * 0.8f);
    // Legs are untouched by the lean.
    CHECK(glm::length(ModelPosition(Model, 5) - core::Vec3{-0.1f, 0.1f, 0.0f}) < 1e-4f);

    // A teleport resets instead of producing a huge acceleration.
    core::Vec3 Velocity{0.0f};
    core::Vec3 Acceleration{0.0f};
    const anim::LocomotionFrameInfo Teleport{
        .EntityWorldPosition = core::WorldPosition64{500.0, 0.0, 0.0},
        .DeltaSec = DeltaSec
    };
    anim::TrackLocomotionVelocity(Teleport, State, Velocity, Acceleration);
    CHECK(glm::length(Acceleration) == 0.0f);
    CHECK(glm::length(Velocity) == 0.0f);
}

TEST_CASE("Body lean tilts the whole body into a turn about the floor under the hips", "[anim][lean]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    anim::LocomotionLeanComponent Settings{};
    Settings.BodyFraction = 0.5f;
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    std::vector<anim::JointLocalTransform> Pose;
    // Hold a sideways acceleration toward the character's right (+X) until the lean has settled.
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        Pose = BindPose(Skeleton);
        anim::ApplyLocomotionLean(
            Skeleton,
            LegJoints(),
            Settings,
            anim::LocomotionFrameInfo{.DeltaSec = 1.0f / 60.0f},
            core::Vec3{0.0f, 0.0f, -3.0f},
            core::Vec3{3.0f, 0.0f, 0.0f},
            State,
            Pose
        );
    }
    const f32 LeanRad = State.LeanRad.x;
    REQUIRE(LeanRad > 0.05f);
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
    // Half the lean tilts the hips (and the legs with them) about the floor point under them: toward the right and
    // down along that arc.
    const core::Vec3 Hips = ModelPosition(Model, 0);
    const f32 BodyRad = LeanRad * Settings.BodyFraction;
    CHECK(Hips.x == Catch::Approx(0.95f * std::sin(BodyRad)).margin(1e-4f));
    CHECK(Hips.y == Catch::Approx(0.95f * std::cos(BodyRad)).margin(1e-4f));
    const core::Vec3 HipsUp = glm::normalize(core::Vec3{Model[0][1]});
    CHECK(std::acos(std::clamp(HipsUp.y, -1.0f, 1.0f)) == Catch::Approx(BodyRad).margin(1e-4f));
    // The spine bends the other half, so the chest leans as far as without the body share.
    const core::Vec3 ChestUp = glm::normalize(core::Vec3{Model[2][1]});
    CHECK(std::acos(std::clamp(ChestUp.y, -1.0f, 1.0f)) == Catch::Approx(LeanRad).margin(1e-3f));
}

TEST_CASE("Lean tips the chest toward the hill it climbs, not on the way down", "[anim][lean]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::LocomotionLeanComponent Settings{};
    const auto ForwardLeanDeg = [&](f32 RiseMps) {
        anim::LocomotionAdjustmentState State;
        std::vector<anim::JointLocalTransform> Pose;
        for (i32 Tick = 0; Tick < 120; ++Tick) {
            Pose = BindPose(Skeleton);
            anim::ApplyLocomotionLean(
                Skeleton,
                LegJoints(),
                Settings,
                anim::LocomotionFrameInfo{.DeltaSec = 1.0f / 60.0f},
                core::Vec3{0.0f, RiseMps, -4.0f},
                core::Vec3{0.0f},
                State,
                Pose
            );
        }
        return glm::degrees(State.LeanRad.y);
    };
    // 4 m/s forward and as much up as a 20 degree slope needs.
    const f32 RiseMps = 4.0f * std::tan(glm::radians(20.0f));
    CHECK(ForwardLeanDeg(RiseMps) == Catch::Approx(20.0f * Settings.UphillFraction).margin(0.2f));
    CHECK(ForwardLeanDeg(0.0f) == Catch::Approx(0.0f).margin(0.01f));
    CHECK(ForwardLeanDeg(-RiseMps) == Catch::Approx(0.0f).margin(0.01f));
}

TEST_CASE("Stride warping lengthens the stride along the travel direction", "[anim][stride]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    const anim::StrideWarpingComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;

    // Left foot 15 cm ahead of the hips, right foot 15 cm behind.
    std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
    Pose[3].Rotation = glm::angleAxis(0.18f, core::Vec3{1.0f, 0.0f, 0.0f});
    Pose[6].Rotation = glm::angleAxis(-0.18f, core::Vec3{1.0f, 0.0f, 0.0f});
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
    const core::Vec3 Hips = ModelPosition(Model, 0);
    const core::Vec3 LeftBefore = ModelPosition(Model, 5);
    const core::Vec3 RightBefore = ModelPosition(Model, 8);
    REQUIRE(LeftBefore.z < Hips.z - 0.05f);  // Ahead: forward is -Z.
    REQUIRE(RightBefore.z > Hips.z + 0.05f);

    // Moving at 2.4 m/s on a 2 m/s clip: stride x1.2.
    const anim::LocomotionFrameInfo Frame{.DeltaSec = 1.0f};
    anim::ApplyStrideWarping(
        Skeleton,
        LegJoints(),
        Settings,
        Frame,
        core::Vec3{0.0f, 0.0f, -2.4f},
        core::Vec2{0.0f, -2.0f},
        State,
        Pose,
        Model,
        Skinning,
        Visit
    );
    CHECK(State.StrideRatio == Catch::Approx(1.2f).margin(0.002f));
    const core::Vec3 LeftAfter = ModelPosition(Model, 5);
    const core::Vec3 RightAfter = ModelPosition(Model, 8);
    CHECK(LeftAfter.z - Hips.z == Catch::Approx((LeftBefore.z - Hips.z) * 1.2f).margin(5e-3f));
    CHECK(RightAfter.z - Hips.z == Catch::Approx((RightBefore.z - Hips.z) * 1.2f).margin(5e-3f));
    CHECK(LeftAfter.x == Catch::Approx(LeftBefore.x).margin(5e-3f));

    // Far faster than the clip: clamped.
    anim::ApplyStrideWarping(
        Skeleton,
        LegJoints(),
        Settings,
        Frame,
        core::Vec3{0.0f, 0.0f, -10.0f},
        core::Vec2{0.0f, -2.0f},
        State,
        Pose,
        Model,
        Skinning,
        Visit
    );
    CHECK(State.StrideRatio == Catch::Approx(Settings.MaxStrideRatio).margin(0.002f));

    // A stair stops the capsule for one tick: the stride only starts to shorten.
    anim::ApplyStrideWarping(
        Skeleton,
        LegJoints(),
        Settings,
        anim::LocomotionFrameInfo{.DeltaSec = 1.0f / 60.0f},
        core::Vec3{0.0f, 0.0f, -0.1f},
        core::Vec2{0.0f, -2.0f},
        State,
        Pose,
        Model,
        Skinning,
        Visit
    );
    CHECK(State.StrideRatio > 1.3f);
    CHECK(State.StrideRatio < Settings.MaxStrideRatio);
}

TEST_CASE("Crouching sinks the hips over planted feet and stands back up", "[anim][crouch]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    anim::CrouchPoseComponent Settings{};
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    const std::vector<anim::JointLocalTransform> Standing = BindPose(Skeleton);
    anim::ComputeModelAndSkinningMatrices(Skeleton, Standing, Model, Skinning, Visit);
    const core::Vec3 Hips = ModelPosition(Model, 0);
    const core::Vec3 Foot = ModelPosition(Model, 5);

    const auto Run = [&](bool Crouching, i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            std::vector<anim::JointLocalTransform> Pose = Standing;
            anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
            anim::ApplyCrouchPose(
                Skeleton,
                LegJoints(),
                Settings,
                anim::LocomotionFrameInfo{.DeltaSec = 1.0f / 60.0f, .Crouching = Crouching},
                State,
                Pose,
                Model,
                Skinning,
                Visit
            );
            CHECK(glm::distance(ModelPosition(Model, 5), Foot) < 0.01f);
        }
    };
    Run(true, 60);
    CHECK(ModelPosition(Model, 0).y == Catch::Approx(Hips.y - Settings.HipsDropM).margin(0.01));
    // On stairs the hips are lower already.
    State.PelvisOffsetM = -0.1f;
    Run(true, 1);
    CHECK(ModelPosition(Model, 0).y == Catch::Approx(Hips.y - Settings.HipsDropM + 0.1f).margin(0.01));
    State.PelvisOffsetM = 0.0f;
    Run(false, 60);
    CHECK(ModelPosition(Model, 0).y == Catch::Approx(Hips.y).margin(0.01));
}

TEST_CASE("Stride warping points forward steps along a sideways travel", "[anim][stride]") {
    const asset::SkeletonAssetData Skeleton = MakeLegSkeleton();
    anim::LocomotionAdjustmentState State;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    std::vector<anim::JointLocalTransform> Pose = BindPose(Skeleton);
    Pose[3].Rotation = glm::angleAxis(0.18f, core::Vec3{1.0f, 0.0f, 0.0f});
    Pose[6].Rotation = glm::angleAxis(-0.18f, core::Vec3{1.0f, 0.0f, 0.0f});
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
    const core::Vec3 Hips = ModelPosition(Model, 0);
    const core::Vec3 LeftBefore = ModelPosition(Model, 5);
    const core::Vec3 RightBefore = ModelPosition(Model, 8);

    // Facing -Z, still travelling to -X while the body turns.
    anim::ApplyStrideWarping(
        Skeleton,
        LegJoints(),
        anim::StrideWarpingComponent{},
        anim::LocomotionFrameInfo{.DeltaSec = 1.0f / 60.0f},
        core::Vec3{-2.0f, 0.0f, 0.0f},
        core::Vec2{0.0f, -2.0f},
        State,
        Pose,
        Model,
        Skinning,
        Visit
    );
    const core::Vec3 LeftAfter = ModelPosition(Model, 5);
    const core::Vec3 RightAfter = ModelPosition(Model, 8);
    CHECK(LeftAfter.x - LeftBefore.x == Catch::Approx(LeftBefore.z - Hips.z).margin(5e-3f));
    CHECK(RightAfter.x - RightBefore.x == Catch::Approx(RightBefore.z - Hips.z).margin(5e-3f));
    CHECK(LeftAfter.z == Catch::Approx(Hips.z).margin(5e-3f));
    CHECK(RightAfter.z == Catch::Approx(Hips.z).margin(5e-3f));
}

#if defined(PLANA_TEST_CONTENT_DIR)

namespace {

struct TransitionRun {
    f32 MaxJointJumpM = 0.0f;
    std::vector<core::Mat4> FinalModel;
    bool AnyFootLocked = false;
};

// Walks the standard animation skeleton forward for 40 ticks (its transform moving at the clip's speed), then switches
// to Jumping and returns the largest joint jump between the last walking tick and the transition tick.
TransitionRun RunWalkThenJump(f32 TransitionHalfLifeSec) {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    anim::AnimationEngine Animation;
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
    // The Animator's half-life is what this measures: the jump state brings none of its own.
    REQUIRE(
        test::LoadPatchedGraph(
            Animation.GetAnimationGraphs(),
            Vfs,
            test::BlendSpaceGraph,
            core::Json{{"states", {{"Jumping", {{"enter_half_life_sec", 0.0}}}}}}
        )
    );

    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Entity = World.Spawn("Mannequin");
    World.AddOrReplace<world::TransformComponent>(Entity);
    World.AddOrReplace<world::MeshComponent>(Entity);
    auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity).TransitionHalfLifeSec = TransitionHalfLifeSec;
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
        core::AnimationGraphPath(test::BlendSpaceGraph);
    World.AddOrReplace<anim::FootLockComponent>(Entity);
    World.AddOrReplace<anim::LocomotionLeanComponent>(Entity);
    World.AddOrReplace<anim::StrideWarpingComponent>(Entity);

    const f32 DeltaSec = 1.0f / 60.0f;
    const f32 WalkSpeedMps = 1.6f;
    TransitionRun Result;
    std::vector<core::Mat4> Before;
    for (i32 Tick = 0; Tick < 41; ++Tick) {
        auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        Transform->Position =
            core::WorldPosition64{0.0, 0.0, static_cast<f64>(-WalkSpeedMps * DeltaSec * static_cast<f32>(Tick))};
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Entity);
        Motion.LocalMoveVelocityMps = core::Vec2{0.0f, -WalkSpeedMps};  // [x, z]: forward is -Z.
        Motion.LocomotionSpeedMps = WalkSpeedMps;
        if (Tick == 40) {
            Motion.Posture = anim::LocomotionAnimationState::Jumping;
            const auto Model = plana::anim::FindModelSpaceMatrices(World, Entity);
            Before.assign(Model.begin(), Model.end());
        }
        test::RunAnimationTick(Animation, World, Assets, Jobs, DeltaSec);
        const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Entity);
        Result.AnyFootLocked =
            Result.AnyFootLocked || Run->Locomotion.LeftFoot.Locked || Run->Locomotion.RightFoot.Locked;
    }
    const auto After = plana::anim::FindModelSpaceMatrices(World, Entity);
    REQUIRE_FALSE(Before.empty());
    REQUIRE(After.size() == Before.size());
    for (usize Joint = 0; Joint < After.size(); ++Joint) {
        Result.MaxJointJumpM =
            std::max(Result.MaxJointJumpM, glm::length(core::Vec3{After[Joint][3]} - core::Vec3{Before[Joint][3]}));
    }
    Result.FinalModel.assign(After.begin(), After.end());
    return Result;
}

}  // namespace

TEST_CASE(
    "Standard animation skeleton: inertialized state change does not pop; foot lock engages while walking",
    "[anim][inertialization][footlock][mannequin]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const f32 DefaultHalfLifeSec = anim::AnimatorComponent{}.TransitionHalfLifeSec;
    const TransitionRun Snap = RunWalkThenJump(0.0f);
    const TransitionRun Inertialized = RunWalkThenJump(DefaultHalfLifeSec);
    const TransitionRun InertializedAgain = RunWalkThenJump(DefaultHalfLifeSec);

    // Without a blend the jump clip's first pose replaces the walk pose in one tick.
    REQUIRE(Snap.MaxJointJumpM > 0.02f);
    CHECK(Inertialized.MaxJointJumpM < Snap.MaxJointJumpM * 0.5f);
    CHECK(Inertialized.AnyFootLocked);

    // Same inputs, same pose.
    REQUIRE(Inertialized.FinalModel.size() == InertializedAgain.FinalModel.size());
    for (usize Joint = 0; Joint < Inertialized.FinalModel.size(); ++Joint) {
        CHECK(Inertialized.FinalModel[Joint] == InertializedAgain.FinalModel[Joint]);
    }
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

// Ankles (model space) of the standard animation skeleton walking at 1.6 m/s over flat ground for 60 ticks. With
// `GroundFoot` a FootPlacement component is fed the way the runtime ground probe does: the ground height under the
// foot, at the planar position the foot was last shown at.
std::vector<core::Vec3> RunWalkFeet(bool GroundFoot) {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    anim::AnimationEngine Animation;
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);

    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Entity = World.Spawn("Mannequin");
    World.AddOrReplace<world::TransformComponent>(Entity);
    World.AddOrReplace<world::MeshComponent>(Entity);
    auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
        core::AnimationGraphPath(test::BlendSpaceGraph);
    if (GroundFoot) {
        World.AddOrReplace<anim::FootPlacementComponent>(Entity);
    }

    std::vector<core::Vec3> Feet;
    for (i32 Tick = 0; Tick < 60; ++Tick) {
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Entity);
        Motion.LocalMoveVelocityMps = core::Vec2{0.0f, -1.6f};
        Motion.LocomotionSpeedMps = 1.6f;
        if (GroundFoot && !Feet.empty()) {
            const f32 SoleM = World.TryGet<anim::FootPlacementComponent>(Entity)->SoleHeightM;
            auto& Foot = World.GetOrAdd<anim::FootPlacementRuntimeComponent>(character::CharacterWrite, Entity);
            const core::Vec3& Left = Feet[Feet.size() - 2];
            const core::Vec3& Right = Feet[Feet.size() - 1];
            Foot.Active = true;
            Foot.Weight = 0.8f;
            Foot.LeftFootTargetModel = core::Vec3{Left.x, SoleM, Left.z};
            Foot.RightFootTargetModel = core::Vec3{Right.x, SoleM, Right.z};
        }
        test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
        const auto Model = plana::anim::FindModelSpaceMatrices(World, Entity);
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(World, Entity);
        REQUIRE(Avatar != nullptr);
        for (const asset::HumanoidBoneId Bone : {asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::RightFoot}) {
            const i32 Joint = Avatar->FindJointIndex(Bone);
            REQUIRE(Joint >= 0);
            Feet.emplace_back(Model[static_cast<usize>(Joint)][3]);
        }
    }
    return Feet;
}

}  // namespace

TEST_CASE(
    "Standard animation skeleton: foot placement on flat ground leaves the walk's feet where the clip puts them",
    "[anim][footplacement][mannequin]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);
    const std::vector<core::Vec3> Clip = RunWalkFeet(false);
    const std::vector<core::Vec3> Placed = RunWalkFeet(true);
    core::Logger::SetConsoleEnabled(PreviousConsole);

    REQUIRE(Clip.size() == Placed.size());
    f32 MaxDragM = 0.0f;
    for (usize Index = 0; Index < Clip.size(); ++Index) {
        const core::Vec3 Delta = Placed[Index] - Clip[Index];
        MaxDragM = std::max(MaxDragM, std::hypot(Delta.x, Delta.z));
    }
    // Chasing last tick's shown foot would drag the feet 10 cm or more behind the clip.
    CHECK(MaxDragM < 0.02f);
}

TEST_CASE(
    "Standard animation skeleton: a sudden speed change moves the blend space over a few ticks",
    "[anim][blendspace][mannequin]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    anim::AnimationEngine Animation;
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
    const f32 HalfLifeSec = Animation.GetAnimationGraphs().Get(test::BlendSpaceGraph)->BlendWeightHalfLifeSec;
    REQUIRE(HalfLifeSec > 0.0f);

    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Entity = World.Spawn("Mannequin");
    World.AddOrReplace<world::TransformComponent>(Entity);
    World.AddOrReplace<world::MeshComponent>(Entity);
    auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
        core::AnimationGraphPath(test::BlendSpaceGraph);

    const f32 DeltaSec = 1.0f / 60.0f;
    const auto StepAt = [&](f32 SpeedMps) {
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Entity);
        Motion.LocalMoveVelocityMps = core::Vec2{0.0f, -SpeedMps};
        Motion.LocomotionSpeedMps = SpeedMps;
        test::RunAnimationTick(Animation, World, Assets, Jobs, DeltaSec);
        return World.TryGet<anim::AnimatorRuntimeComponent>(Entity)->BlendWeights;
    };
    // The first pose blends for the current speed at once; a change then eases every weight in over several ticks.
    std::vector<f32> Previous = StepAt(1.6f);
    REQUIRE_FALSE(Previous.empty());
    const std::vector<f32> Walk = Previous;
    f32 LargestChange = 0.0f;
    for (i32 Tick = 0; Tick < 60; ++Tick) {
        const std::vector<f32> Weights = StepAt(4.0f);
        REQUIRE(Weights.size() == Previous.size());
        f32 Sum = 0.0f;
        for (usize Index = 0; Index < Weights.size(); ++Index) {
            LargestChange = std::max(LargestChange, std::abs(Weights[Index] - Previous[Index]));
            Sum += Weights[Index];
        }
        CHECK(Sum == Catch::Approx(1.0f).margin(0.001f));
        Previous = Weights;
    }
    CHECK(LargestChange > 0.01f);
    CHECK(LargestChange < 0.15f);
    CHECK(*std::ranges::max_element(Previous) > 0.99f);
    CHECK(std::ranges::max_element(Previous) - Previous.begin() != std::ranges::max_element(Walk) - Walk.begin());
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

#endif
