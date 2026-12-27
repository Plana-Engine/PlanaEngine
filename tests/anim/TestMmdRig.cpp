#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <numbers>
#include <ranges>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/anim/MmdRigSolver.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/asset/MmdRig.h"
#include "plana/core/Json.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/MmdRigCooker.h"
#endif

namespace {

using namespace plana;

constexpr u32 Root = 0;
constexpr u32 Hip = 1;
constexpr u32 Knee = 2;
constexpr u32 Ankle = 3;
constexpr u32 LegIk = 4;
constexpr u32 HipTwist = 5;
constexpr u32 RootFollower = 6;
constexpr std::array<u8, 1> IkOn{1u};

[[nodiscard]] asset::SkeletonAssetData MakeLeg() {
    asset::SkeletonAssetData Skeleton{};
    const auto Joint = [](const char* Name, i32 Parent, core::Vec3 Offset) {
        asset::SkeletonJointDescription Description{};
        Description.Name = Name;
        Description.ParentIndex = Parent;
        Description.BindTranslation = Offset;
        return Description;
    };
    Skeleton.Joints = {
        Joint("root", -1, {0.0f, 0.0f, 0.0f}),
        Joint("hip", 0, {0.0f, 0.9f, 0.0f}),
        Joint("knee", 1, {0.0f, -0.45f, 0.0f}),
        Joint("ankle", 2, {0.0f, -0.40f, 0.0f}),
        Joint("leg_ik", 0, {0.0f, 0.05f, 0.0f}),
        Joint("hip_twist", 0, {0.2f, 0.9f, 0.0f}),
        Joint("root_follower", -1, {0.0f, 0.0f, 0.5f}),
    };
    asset::MmdRigData& Rig = Skeleton.MmdRig;
    Rig.EvaluationOrder = {Root, Hip, Knee, Ankle, LegIk, HipTwist, RootFollower};
    asset::MmdIkChainDescription Chain{};
    Chain.IkJoint = LegIk;
    Chain.EffectorJoint = Ankle;
    Chain.LoopCount = 40;
    Chain.LimitAngle = 1.0f;
    Chain.Links = {
        asset::MmdIkLinkDescription{
            .Joint = Knee,
            .HasLimit = true,
            .LimitMin = {0.0087f, 0.0f, 0.0f},
            .LimitMax = {std::numbers::pi_v<f32>, 0.0f, 0.0f},
        },
        asset::MmdIkLinkDescription{.Joint = Hip},
    };
    Rig.IkChains.push_back(Chain);
    Rig.Appends.push_back(
        asset::MmdAppendDescription{.Joint = HipTwist, .Source = Hip, .Ratio = 0.5f, .Rotation = true}
    );
    Rig.Appends.push_back(
        asset::MmdAppendDescription{.Joint = RootFollower, .Source = Root, .Ratio = 1.0f, .Translation = true}
    );
    return Skeleton;
}

[[nodiscard]] std::vector<anim::JointLocalTransform> BindPose(const asset::SkeletonAssetData& Skeleton) {
    std::vector<anim::JointLocalTransform> Poses(Skeleton.Joints.size());
    for (usize Index = 0; Index < Poses.size(); ++Index) {
        Poses[Index].Translation = Skeleton.Joints[Index].BindTranslation;
    }
    return Poses;
}

[[nodiscard]] core::Vec3 ModelPosition(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<anim::JointLocalTransform>& Poses,
    u32 Joint
) {
    core::Mat4 Model{1.0f};
    std::vector<u32> Path;
    for (i32 Cursor = static_cast<i32>(Joint); Cursor >= 0;
         Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex) {
        Path.push_back(static_cast<u32>(Cursor));
    }
    for (const u32 Step : std::views::reverse(Path)) {
        Model = Model * Poses[Step].ToMatrix();
    }
    return core::Vec3{Model[3]};
}

}  // namespace

TEST_CASE("MMD leg IK pulls the ankle onto the IK bone with the knee bending inside its hinge", "[cooker][anim][ik]") {
    const asset::SkeletonAssetData Skeleton = MakeLeg();
    std::vector<anim::JointLocalTransform> Poses = BindPose(Skeleton);
    const core::Vec3 Goal{0.05f, 0.3f, 0.12f};
    Poses[LegIk].Translation = Goal;

    anim::MmdSolveScratch Scratch{};
    anim::MmdSolveStats Stats{};
    anim::SolveMmdRig(Skeleton, IkOn, {}, Poses, Scratch, &Stats);
    CHECK(Stats.IkChainsSolved == 1u);
    CHECK(Stats.IkChainsDisabled == 0u);
    INFO("IK error " << Stats.MaxIkErrorM);
    CHECK(Stats.MaxIkErrorM < 1e-3f);
    CHECK(glm::distance(ModelPosition(Skeleton, Poses, Ankle), Goal) < 1e-3f);

    const core::Quat KneeRotation = Poses[Knee].Rotation;
    const f32 KneeAngle = 2.0f * std::atan2(KneeRotation.x, KneeRotation.w);
    CHECK(std::abs(KneeRotation.y) < 1e-5f);
    CHECK(std::abs(KneeRotation.z) < 1e-5f);
    CHECK(KneeAngle > 0.2f);
    CHECK(KneeAngle <= std::numbers::pi_v<f32>);

    SECTION("the same input gives a bit-identical pose") {
        std::vector<anim::JointLocalTransform> Again = BindPose(Skeleton);
        Again[LegIk].Translation = Goal;
        anim::MmdSolveScratch OtherScratch{};
        anim::SolveMmdRig(Skeleton, IkOn, {}, Again, OtherScratch);
        REQUIRE(Again.size() == Poses.size());
        CHECK(std::memcmp(Again.data(), Poses.data(), Poses.size() * sizeof(anim::JointLocalTransform)) == 0);
    }

    SECTION("a goal out of reach stretches the leg toward it") {
        std::vector<anim::JointLocalTransform> Far = BindPose(Skeleton);
        Far[LegIk].Translation = {0.0f, -1.0f, 0.6f};
        anim::SolveMmdRig(Skeleton, IkOn, {}, Far, Scratch, &Stats);
        const core::Vec3 Ankle3 = ModelPosition(Skeleton, Far, Ankle);
        const core::Vec3 HipPosition = ModelPosition(Skeleton, Far, Hip);
        CHECK(glm::distance(Ankle3, HipPosition) > 0.84f);
        CHECK(
            glm::dot(glm::normalize(Ankle3 - HipPosition), glm::normalize(Far[LegIk].Translation - HipPosition)) >
            0.999f
        );
    }
}

TEST_CASE("A retargeted pose keeps its legs when the MMD rig cancels the hips above them", "[cooker][anim][retarget]") {
    constexpr u32 Hips = 0;
    constexpr u32 HipCancel = 1;
    constexpr u32 Leg = 2;
    constexpr u32 LegDeform = 3;
    asset::SkeletonAssetData Skeleton{};
    Skeleton.Joints.resize(4);
    Skeleton.Joints[Hips].ParentIndex = -1;
    Skeleton.Joints[HipCancel].ParentIndex = static_cast<i32>(Hips);
    Skeleton.Joints[Leg].ParentIndex = static_cast<i32>(HipCancel);
    Skeleton.Joints[LegDeform].ParentIndex = static_cast<i32>(HipCancel);
    Skeleton.MmdRig.EvaluationOrder = {Hips, HipCancel, Leg, LegDeform};
    Skeleton.MmdRig.Appends = {
        asset::MmdAppendDescription{.Joint = HipCancel, .Source = Hips, .Ratio = -1.0f, .Rotation = true},
        asset::MmdAppendDescription{.Joint = LegDeform, .Source = Leg, .Ratio = 1.0f, .Rotation = true},
    };
    asset::HumanoidAvatarData Avatar{};
    Avatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].JointIndex = static_cast<i32>(Hips);
    Avatar.Bones[static_cast<usize>(asset::HumanoidBoneId::LeftUpperLeg)].JointIndex = static_cast<i32>(Leg);

    const std::vector<u32> Skipped = anim::FindAppendsAboveHumanoidBones(Skeleton, Avatar);
    CHECK(Skipped == std::vector<u32>{0u});

    std::vector<anim::JointLocalTransform> Poses = BindPose(Skeleton);
    const core::Quat Bend = glm::angleAxis(0.4f, core::Vec3{1.0f, 0.0f, 0.0f});
    Poses[Hips].Rotation = glm::angleAxis(1.0f, core::Vec3{0.0f, 1.0f, 0.0f});
    Poses[Leg].Rotation = Bend;
    anim::MmdSolveScratch Scratch{};
    anim::SolveMmdRig(Skeleton, {}, Skipped, Poses, Scratch);
    CHECK(Poses[HipCancel].Rotation == core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(std::abs(glm::dot(Poses[LegDeform].Rotation, Bend)) > 1.0f - 1e-6f);
}

TEST_CASE("MMD IK keys switch chains off and append bones follow their source", "[cooker][anim][ik]") {
    const asset::SkeletonAssetData Skeleton = MakeLeg();
    std::vector<anim::JointLocalTransform> Poses = BindPose(Skeleton);
    Poses[LegIk].Translation = {0.05f, 0.3f, 0.12f};
    Poses[Hip].Rotation = glm::angleAxis(0.8f, core::Vec3{1.0f, 0.0f, 0.0f});
    Poses[Root].Translation = {0.1f, 0.0f, -0.2f};

    const std::array<u8, 1> Off{0u};
    anim::MmdSolveScratch Scratch{};
    anim::MmdSolveStats Stats{};
    anim::SolveMmdRig(Skeleton, Off, {}, Poses, Scratch, &Stats);
    CHECK(Stats.IkChainsSolved == 0u);
    CHECK(Stats.IkChainsDisabled == 1u);
    CHECK(Stats.AppendsApplied == 2u);
    CHECK(Poses[Knee].Rotation == core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    const core::Quat Expected = glm::angleAxis(0.4f, core::Vec3{1.0f, 0.0f, 0.0f});
    CHECK(std::abs(glm::dot(Poses[HipTwist].Rotation, Expected)) > 1.0f - 1e-6f);
    CHECK(glm::distance(Poses[RootFollower].Translation, core::Vec3{0.1f, 0.0f, 0.3f}) < 1e-6f);

    SECTION("a clip's IK keys are sampled stepwise per chain") {
        asset::AnimationAssetData Clip{};
        Clip.DurationSec = 2.0f;
        Clip.KeyframeTimes = {0.0f, 1.0f};
        Clip.KeyframeValues = {1.0f, 0.0f};
        asset::AnimationChannelBinaryDescription Channel{};
        Channel.TargetProperty = asset::AnimationTargetProperty::IkEnabled;
        Channel.Interpolation = asset::AnimationInterpolation::Step;
        Channel.TargetJointIndex = LegIk;
        Channel.FirstTimeIndex = 0;
        Channel.FirstValueIndex = 0;
        Channel.SampleCount = 2;
        Channel.ValueArity = 1;
        Clip.Channels.push_back(Channel);
        std::vector<u8> Enabled;
        anim::SampleMmdIkEnabled(Skeleton.MmdRig, Clip, 0.5f, Enabled);
        REQUIRE(Enabled.size() == 1u);
        CHECK(Enabled[0] == 1u);
        anim::SampleMmdIkEnabled(Skeleton.MmdRig, Clip, 1.5f, Enabled);
        CHECK(Enabled[0] == 0u);
        Clip.Channels.clear();
        anim::SampleMmdIkEnabled(Skeleton.MmdRig, Clip, 1.5f, Enabled);
        CHECK(Enabled[0] == 1u);
    }
}

#if defined(PLANA_HAS_COOKER)

#endif
