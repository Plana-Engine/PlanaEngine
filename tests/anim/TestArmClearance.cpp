#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "plana/anim/HumanoidRetargeter.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"

namespace {

using namespace plana;
using asset::HumanoidBoneId;

constexpr f32 ArmM = 0.2f;
constexpr f32 HandRadiusM = 0.03f;

struct Rig {
    asset::SkeletonAssetData Skeleton;
    asset::HumanoidAvatarData Avatar;
};

// Hips at the origin and two straight arms that hang down from the shoulders.
[[nodiscard]] Rig MakeRig(u64 Hash, f32 ShoulderM, f32 BodyRadiusM) {
    Rig Made;
    Made.Skeleton.ContentHash = core::Uuid{Hash, Hash};
    const auto AddBone = [&Made](HumanoidBoneId Bone, i32 Parent, const core::Vec3& TranslationM) {
        const auto Joint = static_cast<i32>(Made.Skeleton.Joints.size());
        Made.Skeleton.Joints.push_back({
            .Name = asset::HumanoidBoneIdToVrmName(Bone),
            .ParentIndex = Parent,
            .BindTranslation = TranslationM,
        });
        Made.Avatar.Bones[static_cast<usize>(Bone)].JointIndex = Joint;
        return Joint;
    };
    const i32 Hips = AddBone(HumanoidBoneId::Hips, -1, {0.0f, 0.0f, 0.0f});
    const auto AddArm = [&](HumanoidBoneId Upper, HumanoidBoneId Lower, HumanoidBoneId Hand, f32 SideM) {
        const i32 Shoulder = AddBone(Upper, Hips, {SideM, 2.0f * ArmM, 0.0f});
        const i32 Elbow = AddBone(Lower, Shoulder, {0.0f, -ArmM, 0.0f});
        AddBone(Hand, Elbow, {0.0f, -ArmM, 0.0f});
        Made.Avatar.BodyShapes.push_back({.Bone = Hand, .StartRadiusM = HandRadiusM, .EndRadiusM = HandRadiusM});
    };
    AddArm(HumanoidBoneId::LeftUpperArm, HumanoidBoneId::LeftLowerArm, HumanoidBoneId::LeftHand, -ShoulderM);
    AddArm(HumanoidBoneId::RightUpperArm, HumanoidBoneId::RightLowerArm, HumanoidBoneId::RightHand, ShoulderM);
    Made.Avatar.BodyShapes.push_back({
        .Bone = HumanoidBoneId::Hips,
        .StartM = {0.0f, -0.1f, 0.0f},
        .EndM = {0.0f, 0.1f, 0.0f},
        .StartRadiusM = BodyRadiusM,
        .EndRadiusM = BodyRadiusM,
    });
    return Made;
}

struct HandPositions {
    core::Vec3 LeftM{0.0f};
    core::Vec3 RightM{0.0f};
};

// The hands of the target after it plays a clip in which the source stands in its bind pose, turned at the shoulders.
[[nodiscard]] HandPositions PlayOn(const Rig& Target, f32 SwingRad = 0.0f) {
    const Rig Source = MakeRig(1u, 0.25f, 0.1f);
    const core::Quat Swing = glm::angleAxis(SwingRad, core::Vec3{1.0f, 0.0f, 0.0f});
    asset::AnimationAssetData Clip;
    Clip.DurationSec = 1.0f;
    Clip.KeyframeTimes = {0.0f};
    Clip.KeyframeValues = {Swing.x, Swing.y, Swing.z, Swing.w};
    for (const HumanoidBoneId Bone : {HumanoidBoneId::LeftUpperArm, HumanoidBoneId::RightUpperArm}) {
        Clip.Channels.push_back({
            .TargetJointIndex = static_cast<u32>(Source.Avatar.FindJointIndex(Bone)),
            .TargetProperty = asset::AnimationTargetProperty::Rotation,
            .Interpolation = asset::AnimationInterpolation::Linear,
            .SampleCount = 1u,
        });
    }
    const anim::RetargetRigPair Pair =
        anim::BuildRetargetRigPair(&Source.Skeleton, Source.Avatar, Target.Skeleton, Target.Avatar);
    std::vector<anim::JointLocalTransform> Pose;
    anim::AnimationWorkerScratch Scratch;
    anim::SampleClipRetargeted(Target.Skeleton, Clip, &Source.Skeleton, &Pair, 0.0f, false, Pose, Scratch);
    std::vector<core::Mat4> Model;
    anim::ComputeModelMatrices(Target.Skeleton, Pose, Model);
    const auto At = [&](HumanoidBoneId Bone) {
        return core::Vec3{Model[static_cast<usize>(Target.Avatar.FindJointIndex(Bone))][3]};
    };
    return {.LeftM = At(HumanoidBoneId::LeftHand), .RightM = At(HumanoidBoneId::RightHand)};
}

}  // namespace

TEST_CASE("A retargeted clip keeps the hands of a wide body outside it and close to it", "[anim][retarget]") {
    constexpr f32 BodyRadiusM = 0.15f;
    const HandPositions Hands = PlayOn(MakeRig(2u, 0.12f, BodyRadiusM));
    CHECK(Hands.RightM.x >= BodyRadiusM + HandRadiusM - 0.002f);
    CHECK(Hands.RightM.x < BodyRadiusM + HandRadiusM + 0.017f);
    CHECK(Hands.LeftM.x == Catch::Approx(-Hands.RightM.x).margin(1e-4));
    CHECK(Hands.RightM.z == Catch::Approx(0.0f).margin(1e-4));
}

TEST_CASE("A retargeted clip leaves arms that touch nothing as they are", "[anim][retarget]") {
    const HandPositions Hands = PlayOn(MakeRig(2u, 0.12f, 0.05f));
    CHECK(Hands.RightM.x == Catch::Approx(0.12f).margin(1e-5));
    CHECK(Hands.RightM.y == Catch::Approx(0.0f).margin(1e-5));
}

TEST_CASE("An arm that swings through a skirt under its shoulder is pushed without a jerk", "[anim][retarget]") {
    Rig Target = MakeRig(2u, 0.12f, 0.12f);
    Target.Avatar.BodyShapes.push_back({
        .Bone = HumanoidBoneId::Hips,
        .StartM = {0.12f, 0.1f, 0.0f},
        .EndM = {0.12f, -0.1f, 0.0f},
        .StartRadiusM = 0.1f,
        .EndRadiusM = 0.15f,
        .FlatEnds = true,
    });
    constexpr f32 StepRad = 0.02f;
    core::Vec3 LastM = PlayOn(Target, -1.0f).RightM;
    for (u32 Step = 1; Step < 100u; ++Step) {
        const f32 SwingRad = -1.0f + static_cast<f32>(Step) * StepRad;
        INFO("swing " << SwingRad);
        const core::Vec3 HandM = PlayOn(Target, SwingRad).RightM;
        CHECK(glm::distance(HandM, LastM) < 3.0f * StepRad * 2.0f * ArmM);
        LastM = HandM;
    }
}
