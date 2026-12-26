#include "plana/anim/TwoBoneIk.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "plana/core/Assert.h"

namespace plana::anim {

namespace {

[[nodiscard]] core::Quat ComputeBindModelRotation(const asset::SkeletonAssetData& Skeleton, usize JointIndex) noexcept {
    const usize JointCount = Skeleton.Joints.size();
    if (JointIndex >= JointCount) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Quat ModelRotation = Skeleton.Joints[JointIndex].BindRotation;
    i32 ParentIndex = Skeleton.Joints[JointIndex].ParentIndex;
    while (IsValidJointIndex(ParentIndex, JointCount)) {
        ModelRotation = glm::normalize(Skeleton.Joints[static_cast<usize>(ParentIndex)].BindRotation * ModelRotation);
        ParentIndex = Skeleton.Joints[static_cast<usize>(ParentIndex)].ParentIndex;
    }
    return ModelRotation;
}

[[nodiscard]] core::Quat SafeRotationBetweenVectors(
    const core::Vec3& FromDirection,
    const core::Vec3& ToDirection
) noexcept {
    const f32 FromLengthSquared = glm::dot(FromDirection, FromDirection);
    const f32 ToLengthSquared = glm::dot(ToDirection, ToDirection);
    if (FromLengthSquared <= 1e-10f || ToLengthSquared <= 1e-10f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    return core::ShortestArcRotation(
        FromDirection / std::sqrt(FromLengthSquared),
        ToDirection / std::sqrt(ToLengthSquared)
    );
}

class SkeletonPoseEdit {
public:
    SkeletonPoseEdit(
        const asset::SkeletonAssetData& InSkeleton,
        std::vector<JointLocalTransform>& InOutLocalPoses,
        std::vector<core::Mat4>& InOutModelMatrices
    )
        : Skeleton(InSkeleton)
        , LocalPoses(InOutLocalPoses)
        , ModelMatrices(InOutModelMatrices) {
        if (ModelMatrices.size() < Skeleton.Joints.size()) {
            ComputeModelMatrices(Skeleton, LocalPoses, ModelMatrices);
        }
    }

    [[nodiscard]] core::Vec3 ModelPosition(usize Joint) const {
        return core::Vec3{ModelMatrices[Joint][3]};
    }

    [[nodiscard]] core::Quat ModelRotation(usize Joint) const {
        return core::ExtractRotation(ModelMatrices[Joint]);
    }

    [[nodiscard]] core::Quat ToLocalRotation(usize Joint, const core::Quat& GoalModelRotation) const {
        const i32 Parent = Skeleton.Joints[Joint].ParentIndex;
        const core::Quat ParentRotation = IsValidJointIndex(Parent, Skeleton.Joints.size())
            ? core::ExtractRotation(ModelMatrices[static_cast<usize>(Parent)])
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        return glm::normalize(glm::inverse(ParentRotation) * GoalModelRotation);
    }

    void BlendLocalRotation(usize Joint, const core::Quat& Goal, f32 Weight) {
        SetLocalRotation(Joint, core::SlerpShortest(LocalPoses[Joint].Rotation, Goal, Weight));
    }

    // Every joint below this one comes later in the list and has a parent at or after it.
    void SetLocalRotation(usize Joint, const core::Quat& Rotation) {
        LocalPoses[Joint].Rotation = Rotation;
        UpdateModelMatrix(Joint);
        for (usize Later = Joint + 1; Later < Skeleton.Joints.size(); ++Later) {
            if (std::cmp_greater_equal(Skeleton.Joints[Later].ParentIndex, Joint)) {
                UpdateModelMatrix(Later);
            }
        }
    }

    const asset::SkeletonAssetData& Skeleton;
    std::vector<JointLocalTransform>& LocalPoses;

private:
    void UpdateModelMatrix(usize Joint) {
        const i32 Parent = Skeleton.Joints[Joint].ParentIndex;
        const core::Mat4 Local = LocalPoses[Joint].ToMatrix();
        ModelMatrices[Joint] = Parent < 0 ? Local : ModelMatrices[static_cast<usize>(Parent)] * Local;
    }

    std::vector<core::Mat4>& ModelMatrices;
};

[[nodiscard]] f32 InteriorAngleRad(f32 LengthAb, f32 LengthBc, f32 LengthAc) {
    return std::acos(
        std::clamp(
            (LengthAb * LengthAb + LengthBc * LengthBc - LengthAc * LengthAc) / (2.0f * LengthAb * LengthBc),
            -1.0f,
            1.0f
        )
    );
}

// A knee closer than this to the hip-ankle line points nowhere: the pole vector decides instead of the pose.
constexpr f32 StraightKneeOffsetM = 0.03f;

[[nodiscard]] core::Vec3 FindBendAxis(
    const core::Vec3& UpperBone,
    const core::Vec3& LowerBone,
    const core::Vec3& Pole,
    const core::Vec3& ToTarget
) {
    const core::Vec3 PoleAxis = core::SafeNormalize(glm::cross(Pole, ToTarget), -core::Axis::Right);
    return core::SafeNormalize(
        glm::cross(UpperBone, LowerBone) + (PoleAxis * StraightKneeOffsetM * glm::length(LowerBone)),
        PoleAxis
    );
}

// Turns the middle joint about the line to the target until it lies on the pole vector's side.
[[nodiscard]] core::Quat FindPoleTwist(
    const core::Vec3& UpperBone,
    const core::Vec3& Pole,
    const core::Vec3& UnitTarget
) {
    const core::Vec3 Knee = UpperBone - UnitTarget * glm::dot(UpperBone, UnitTarget);
    const core::Vec3 PoleSide = Pole - UnitTarget * glm::dot(Pole, UnitTarget);
    const f32 TwistRad = std::atan2(glm::dot(UnitTarget, glm::cross(Knee, PoleSide)), glm::dot(Knee, PoleSide));
    return glm::angleAxis(TwistRad * std::min(glm::length(Knee) / StraightKneeOffsetM, 1.0f), UnitTarget);
}

void TurnBoneToward(SkeletonPoseEdit& Pose, usize Joint, const core::Vec3& Bone, const core::Vec3& Goal, f32 Weight) {
    const core::Quat Turned = SafeRotationBetweenVectors(Bone, Goal) * Pose.ModelRotation(Joint);
    Pose.BlendLocalRotation(Joint, Pose.ToLocalRotation(Joint, Turned), Weight);
}

// Turns each bone the shortest way, so neither twists. The bend stays on its posed side.
void ReachKeepingBend(SkeletonPoseEdit& Pose, const TwoBoneIkTarget& Target, f32 ReachedDistance) {
    const auto RootIndex = static_cast<usize>(Target.RootJointIndex);
    const auto MidIndex = static_cast<usize>(Target.MidJointIndex);
    const auto EndIndex = static_cast<usize>(Target.EndJointIndex);
    const core::Vec3 Root = Pose.ModelPosition(RootIndex);
    const core::Vec3 Upper = Pose.ModelPosition(MidIndex) - Root;
    const core::Vec3 Lower = Pose.ModelPosition(EndIndex) - Pose.ModelPosition(MidIndex);
    const core::Vec3 Reach = glm::normalize(Target.TargetModelPosition - Root);
    const core::Vec3 PosedReach = glm::normalize(Upper + Lower);
    const core::Vec3 PosedSide = Upper - (PosedReach * glm::dot(Upper, PosedReach));
    const core::Quat TurnFromBind =
        Pose.ModelRotation(RootIndex) * glm::inverse(ComputeBindModelRotation(Pose.Skeleton, RootIndex));
    const core::Vec3 Pole = TurnFromBind * Target.PoleVectorModelDirection;
    const core::Vec3 Side = PosedSide + (Pole * StraightKneeOffsetM);
    const core::Vec3 UnitSide = core::SafeNormalize(Side - (Reach * glm::dot(Side, Reach)), Pole);
    const f32 LengthAb = glm::length(Upper);
    const f32 RootRad = InteriorAngleRad(LengthAb, ReachedDistance, glm::length(Lower));
    const core::Vec3 GoalUpper = ((Reach * std::cos(RootRad)) + (UnitSide * std::sin(RootRad))) * LengthAb;
    TurnBoneToward(Pose, RootIndex, Upper, GoalUpper, Target.Weight);
    const core::Vec3 Turned = Pose.ModelPosition(EndIndex) - Pose.ModelPosition(MidIndex);
    TurnBoneToward(Pose, MidIndex, Turned, (Reach * ReachedDistance) - GoalUpper, Target.Weight);
}

[[nodiscard]] core::Quat TiltTowardNormal(const core::Vec3& Normal, f32 MaxTiltRad) {
    const core::Quat NoTilt{1.0f, 0.0f, 0.0f, 0.0f};
    const f32 LengthSquared = glm::dot(Normal, Normal);
    if (LengthSquared <= 1e-6f) {
        return NoTilt;
    }
    const core::Vec3 UnitNormal = Normal / std::sqrt(LengthSquared);
    const f32 TiltRad = std::acos(std::clamp(glm::dot(core::Axis::Up, UnitNormal), -1.0f, 1.0f));
    const core::Vec3 TiltAxis = glm::cross(core::Axis::Up, UnitNormal);
    if (TiltRad <= 1e-4f || glm::dot(TiltAxis, TiltAxis) <= 1e-8f) {
        return NoTilt;
    }
    return glm::angleAxis(std::min(TiltRad, std::clamp(MaxTiltRad, 0.0f, 1.25f)), glm::normalize(TiltAxis));
}

void RotateEndJoint(
    SkeletonPoseEdit& Pose,
    const TwoBoneIkTarget& Target,
    usize EndIndex,
    const core::Quat& AnimatedRotation
) {
    if (Target.OverrideEndModelRotation && Target.EndRotationWeight > 1e-4f) {
        Pose.BlendLocalRotation(
            EndIndex,
            Pose.ToLocalRotation(EndIndex, Target.TargetEndModelRotation),
            std::clamp(Target.Weight * Target.EndRotationWeight, 0.0f, 1.0f)
        );
    } else if (Target.AlignEndNormal) {
        const core::Quat Tilt = TiltTowardNormal(Target.TargetEndModelNormal, Target.MaxEndTiltRad);
        Pose.BlendLocalRotation(
            EndIndex,
            Pose.ToLocalRotation(EndIndex, glm::normalize(Tilt * AnimatedRotation)),
            Target.Weight
        );
    }
}

struct LookAtAim {
    f32 YawRad = 0.0f;
    f32 PitchRad = 0.0f;
    f32 EyeYawRad = 0.0f;
    f32 EyePitchRad = 0.0f;
    f32 Weight = 0.0f;
};

[[nodiscard]] LookAtAim FindLookAtAim(const LookAtIkTarget& Target, const core::Vec3& Direction) {
    const f32 YawRad = core::YawOf(Direction);
    const f32 HorizontalLength = std::sqrt(Direction.x * Direction.x + Direction.z * Direction.z);
    const f32 PitchRad = std::atan2(Direction.y, std::max(1e-4f, HorizontalLength));
    const f32 MaxYawRad = std::clamp(Target.MaxYawRad, 0.05f, 2.4f);
    const f32 MaxPitchRad = std::clamp(Target.MaxPitchRad, 0.05f, 1.45f);
    const f32 RearFade = std::clamp(1.0f - (std::abs(YawRad) - MaxYawRad) / 0.85f, 0.0f, 1.0f);
    LookAtAim Aim;
    Aim.YawRad = std::clamp(YawRad, -MaxYawRad, MaxYawRad);
    Aim.PitchRad = std::clamp(PitchRad, -MaxPitchRad, MaxPitchRad);
    Aim.EyeYawRad = std::clamp(YawRad - Aim.YawRad, -0.21f, 0.21f);
    Aim.EyePitchRad = std::clamp(PitchRad - Aim.PitchRad, -0.18f, 0.18f);
    Aim.Weight = std::clamp(Target.Weight * RearFade, 0.0f, 1.0f);
    return Aim;
}

[[nodiscard]] core::Quat YawThenPitch(f32 YawRad, f32 PitchRad) {
    return glm::normalize(glm::angleAxis(YawRad, core::Axis::Up) * glm::angleAxis(PitchRad, core::Axis::Right));
}

void TurnInModelSpace(SkeletonPoseEdit& Pose, i32 Joint, const core::Quat& ModelTurn) {
    const auto Index = static_cast<usize>(Joint);
    Pose.SetLocalRotation(Index, Pose.ToLocalRotation(Index, glm::normalize(ModelTurn * Pose.ModelRotation(Index))));
}

}  // namespace

void ComputeModelMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices
) {
    const usize JointCount = Skeleton.Joints.size();
    OutModelMatrices.resize(JointCount, core::Mat4{1.0f});
    if (LocalPoses.size() < JointCount) {
        return;
    }
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        const i32 ParentIndex = Skeleton.Joints[JIndex].ParentIndex;
        const core::Mat4 LocalMatrix = LocalPoses[JIndex].ToMatrix();
        if (ParentIndex < 0) {
            OutModelMatrices[JIndex] = LocalMatrix;
            continue;
        }
        PLANA_ASSERT(std::cmp_less(ParentIndex, JIndex), "joint {} comes before its parent {}", JIndex, ParentIndex);
        OutModelMatrices[JIndex] = OutModelMatrices[static_cast<usize>(ParentIndex)] * LocalMatrix;
    }
}

void ComputeSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
) {
    const usize JointCount = Skeleton.Joints.size();
    OutSkinningMatrices.resize(JointCount, core::Mat4{1.0f});
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        OutSkinningMatrices[JIndex] = ModelMatrices[JIndex] * Skeleton.Joints[JIndex].InverseBindMatrix;
    }
}

void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
) {
    ComputeModelMatrices(Skeleton, LocalPoses, OutModelMatrices);
    ComputeSkinningMatrices(Skeleton, OutModelMatrices, OutSkinningMatrices);
}

void SolveTwoBoneIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    const TwoBoneIkTarget& Target
) {
    const usize JointCount = Skeleton.Joints.size();
    if (!Target.Enabled || Target.Weight <= 1e-4f || JointCount == 0 || InOutLocalPoses.size() < JointCount) {
        return;
    }
    if (!IsValidJointIndex(Target.RootJointIndex, JointCount) || !IsValidJointIndex(Target.MidJointIndex, JointCount) ||
        !IsValidJointIndex(Target.EndJointIndex, JointCount)) {
        return;
    }

    const auto RootIndex = static_cast<usize>(Target.RootJointIndex);
    const auto MidIndex = static_cast<usize>(Target.MidJointIndex);
    const auto EndIndex = static_cast<usize>(Target.EndJointIndex);
    SkeletonPoseEdit Pose(Skeleton, InOutLocalPoses, InOutModelMatrices);
    const core::Quat AnimatedEndRotation = Pose.ModelRotation(EndIndex);
    const core::Vec3 Root = Pose.ModelPosition(RootIndex);
    const core::Vec3 Mid = Pose.ModelPosition(MidIndex);
    const core::Vec3 End = Pose.ModelPosition(EndIndex);
    const f32 LengthAb = glm::length(Mid - Root);
    const f32 LengthBc = glm::length(End - Mid);
    const f32 LengthAc = glm::length(End - Root);
    const core::Vec3 ToTarget = Target.TargetModelPosition - Root;
    const f32 TargetDistance = glm::length(ToTarget);
    if (LengthAb <= 1e-4f || LengthBc <= 1e-4f || LengthAc <= 1e-4f || TargetDistance <= 1e-4f) {
        return;
    }

    const f32 MinReach = std::abs(LengthAb - LengthBc) + 1e-3f;
    const f32 MaxReach = std::max(MinReach, (LengthAb + LengthBc) - 1e-3f);
    const f32 ReachedDistance = std::clamp(TargetDistance, MinReach, MaxReach);
    const f32 BendRad =
        InteriorAngleRad(LengthAb, LengthBc, LengthAc) - InteriorAngleRad(LengthAb, LengthBc, ReachedDistance);
    if (Target.KeepsPosedBend) {
        ReachKeepingBend(Pose, Target, ReachedDistance);
        RotateEndJoint(Pose, Target, EndIndex, AnimatedEndRotation);
        return;
    }
    const core::Vec3 BendAxis = FindBendAxis(Mid - Root, End - Mid, Target.PoleVectorModelDirection, ToTarget);
    const core::Vec3 LocalBendAxis = glm::inverse(Pose.ModelRotation(MidIndex)) * BendAxis;
    Pose.BlendLocalRotation(
        MidIndex,
        glm::normalize(InOutLocalPoses[MidIndex].Rotation * glm::angleAxis(BendRad, LocalBendAxis)),
        Target.Weight
    );

    const core::Quat Swing = SafeRotationBetweenVectors(Pose.ModelPosition(EndIndex) - Root, ToTarget);
    const core::Quat PoleTwist = FindPoleTwist(
        Swing * (Pose.ModelPosition(MidIndex) - Root),
        Target.PoleVectorModelDirection,
        ToTarget / TargetDistance
    );
    const core::Quat RootRotation = glm::normalize(PoleTwist * Swing * Pose.ModelRotation(RootIndex));
    Pose.BlendLocalRotation(RootIndex, Pose.ToLocalRotation(RootIndex, RootRotation), Target.Weight);

    RotateEndJoint(Pose, Target, EndIndex, AnimatedEndRotation);
}

void SolveLookAtIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    const LookAtIkTarget& Target
) {
    const usize JointCount = Skeleton.Joints.size();
    if (!Target.Enabled || Target.Weight <= 1e-4f || !IsValidJointIndex(Target.HeadJointIndex, JointCount) ||
        InOutLocalPoses.size() < JointCount) {
        return;
    }

    SkeletonPoseEdit Pose(Skeleton, InOutLocalPoses, InOutModelMatrices);
    const auto HeadIndex = static_cast<usize>(Target.HeadJointIndex);
    const core::Vec3 ToTarget = Target.TargetModelPosition - Pose.ModelPosition(HeadIndex);
    const f32 Distance = glm::length(ToTarget);
    if (Distance <= 0.05f) {
        return;
    }
    const LookAtAim Aim = FindLookAtAim(Target, ToTarget / Distance);
    if (Aim.Weight <= 1e-4f) {
        return;
    }

    const core::Quat HeadTPose = Target.HasHeadTPoseModelRotation ? glm::normalize(Target.HeadTPoseModelRotation)
                                                                  : ComputeBindModelRotation(Skeleton, HeadIndex);
    const core::Quat AimedHead = glm::normalize(YawThenPitch(Aim.YawRad, Aim.PitchRad) * HeadTPose);
    const core::Quat FullTurn = glm::normalize(AimedHead * glm::inverse(Pose.ModelRotation(HeadIndex)));
    const auto TakeShareOfTurn = [&](i32 Joint, f32 Share) {
        const core::Quat NoTurn{1.0f, 0.0f, 0.0f, 0.0f};
        TurnInModelSpace(Pose, Joint, core::SlerpShortest(NoTurn, FullTurn, Aim.Weight * Share));
    };
    f32 HeadShare = 1.0f;
    if (IsValidJointIndex(Target.UpperChestJointIndex, JointCount)) {
        TakeShareOfTurn(Target.UpperChestJointIndex, 0.15f);
        HeadShare -= 0.15f;
    }
    if (IsValidJointIndex(Target.NeckJointIndex, JointCount)) {
        TakeShareOfTurn(Target.NeckJointIndex, 0.35f);
        HeadShare -= 0.35f;
    }
    TakeShareOfTurn(Target.HeadJointIndex, HeadShare);

    if (std::abs(Aim.EyeYawRad) > 1e-3f || std::abs(Aim.EyePitchRad) > 1e-3f) {
        const core::Quat EyeTurn = YawThenPitch(Aim.EyeYawRad * Aim.Weight, Aim.EyePitchRad * Aim.Weight);
        for (const i32 Eye : {Target.LeftEyeJointIndex, Target.RightEyeJointIndex}) {
            if (IsValidJointIndex(Eye, JointCount)) {
                TurnInModelSpace(Pose, Eye, EyeTurn);
            }
        }
    }
}

}  // namespace plana::anim
