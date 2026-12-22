#include "plana/anim/TwoBoneIk.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace plana::anim {

namespace {

[[nodiscard]] core::Quat ComputeBindModelRotation(const asset::SkeletonAssetData& Skeleton, usize JointIndex) noexcept {
    const usize JointCount = Skeleton.Joints.size();
    if (JointIndex >= JointCount) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Quat ModelRotation = Skeleton.Joints[JointIndex].BindRotation;
    i32 ParentIndex = Skeleton.Joints[JointIndex].ParentIndex;
    usize GuardHops = 0u;
    while (IsValidJointIndex(ParentIndex, JointCount) && GuardHops < JointCount) {
        ModelRotation = glm::normalize(Skeleton.Joints[static_cast<usize>(ParentIndex)].BindRotation * ModelRotation);
        ParentIndex = Skeleton.Joints[static_cast<usize>(ParentIndex)].ParentIndex;
        ++GuardHops;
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
        std::vector<core::Mat4>& InOutModelMatrices,
        std::vector<core::Mat4>& InOutSkinningMatrices,
        std::vector<u8>& VisitScratch
    )
        : Skeleton(InSkeleton)
        , LocalPoses(InOutLocalPoses)
        , ModelMatrices(InOutModelMatrices)
        , SkinningMatrices(InOutSkinningMatrices)
        , VisitState(VisitScratch) {
        if (ModelMatrices.size() < Skeleton.Joints.size()) {
            RefreshMatrices();
        }
    }

    void RefreshMatrices() {
        ComputeModelAndSkinningMatrices(Skeleton, LocalPoses, ModelMatrices, SkinningMatrices, VisitState);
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
        LocalPoses[Joint].Rotation = core::SlerpShortest(LocalPoses[Joint].Rotation, Goal, Weight);
        RefreshMatrices();
    }

    const asset::SkeletonAssetData& Skeleton;
    std::vector<JointLocalTransform>& LocalPoses;

private:
    std::vector<core::Mat4>& ModelMatrices;
    std::vector<core::Mat4>& SkinningMatrices;
    std::vector<u8>& VisitState;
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

[[nodiscard]] core::Vec3 FindBendAxis(
    const core::Vec3& UpperBone,
    const core::Vec3& LowerBone,
    const core::Vec3& Pole,
    const core::Vec3& ToTarget
) {
    for (const core::Vec3& Axis : {glm::cross(UpperBone, LowerBone), glm::cross(Pole, ToTarget)}) {
        if (glm::dot(Axis, Axis) >= 1e-6f) {
            return glm::normalize(Axis);
        }
    }
    return -core::Axis::Right;
}

// Turns the middle joint about the line to the target until it lies on the pole vector's side.
[[nodiscard]] core::Quat FindPoleTwist(
    const core::Vec3& UpperBone,
    const core::Vec3& Pole,
    const core::Vec3& UnitTarget
) {
    const core::Vec3 Knee = UpperBone - UnitTarget * glm::dot(UpperBone, UnitTarget);
    const core::Vec3 PoleSide = Pole - UnitTarget * glm::dot(Pole, UnitTarget);
    if (glm::dot(Knee, Knee) <= 1e-6f || glm::dot(PoleSide, PoleSide) <= 1e-6f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const core::Vec3 UnitKnee = glm::normalize(Knee);
    const core::Vec3 UnitPole = glm::normalize(PoleSide);
    const f32 TwistRad = std::atan2(
        glm::dot(UnitTarget, glm::cross(UnitKnee, UnitPole)),
        std::clamp(glm::dot(UnitKnee, UnitPole), -1.0f, 1.0f)
    );
    return glm::angleAxis(TwistRad, UnitTarget);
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
    const f32 PitchRad = -std::atan2(Direction.y, std::max(1e-4f, HorizontalLength));
    const f32 MaxYawRad =
        std::clamp(std::isfinite(Target.MaxYawRad) ? Target.MaxYawRad : LookAtIkTarget{}.MaxYawRad, 0.05f, 2.4f);
    const f32 MaxPitchRad =
        std::clamp(std::isfinite(Target.MaxPitchRad) ? Target.MaxPitchRad : LookAtIkTarget{}.MaxPitchRad, 0.05f, 1.45f);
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
    return glm::normalize(glm::angleAxis(YawRad, core::Axis::Up) * glm::angleAxis(PitchRad, -core::Axis::Right));
}

void TurnInModelSpace(SkeletonPoseEdit& Pose, i32 Joint, const core::Quat& ModelTurn) {
    const auto Index = static_cast<usize>(Joint);
    Pose.LocalPoses[Index].Rotation =
        Pose.ToLocalRotation(Index, glm::normalize(ModelTurn * Pose.ModelRotation(Index)));
    Pose.RefreshMatrices();
}

}  // namespace

void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices,
    std::vector<u8>& ScratchVisitState
) {
    const usize JointCount = Skeleton.Joints.size();
    OutModelMatrices.resize(JointCount, core::Mat4{1.0f});
    OutSkinningMatrices.resize(JointCount, core::Mat4{1.0f});
    if (JointCount == 0 || LocalPoses.size() < JointCount) {
        return;
    }

    ScratchVisitState.assign(JointCount, 0u);
    auto EvaluateJoint = [&](auto&& Self, usize JIndex) -> void {
        if (ScratchVisitState[JIndex] == 2u) {
            return;
        }
        if (ScratchVisitState[JIndex] == 1u) {
            OutModelMatrices[JIndex] = LocalPoses[JIndex].ToMatrix();
            ScratchVisitState[JIndex] = 2u;
            return;
        }
        ScratchVisitState[JIndex] = 1u;
        const i32 ParentIndex = Skeleton.Joints[JIndex].ParentIndex;
        const core::Mat4 LocalMatrix = LocalPoses[JIndex].ToMatrix();
        if (IsValidJointIndex(ParentIndex, JointCount)) {
            Self(Self, static_cast<usize>(ParentIndex));
            OutModelMatrices[JIndex] = OutModelMatrices[static_cast<usize>(ParentIndex)] * LocalMatrix;
        } else {
            OutModelMatrices[JIndex] = LocalMatrix;
        }
        ScratchVisitState[JIndex] = 2u;
    };

    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        EvaluateJoint(EvaluateJoint, JIndex);
        OutSkinningMatrices[JIndex] = OutModelMatrices[JIndex] * Skeleton.Joints[JIndex].InverseBindMatrix;
    }
}

void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
) {
    std::vector<u8> LocalScratch;
    ComputeModelAndSkinningMatrices(Skeleton, LocalPoses, OutModelMatrices, OutSkinningMatrices, LocalScratch);
}

bool SolveTwoBoneIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    const TwoBoneIkTarget& Target,
    std::vector<u8>* OptionalVisitScratch
) {
    const usize JointCount = Skeleton.Joints.size();
    if (!Target.Enabled || !std::isfinite(Target.Weight) || Target.Weight <= 1e-4f ||
        !core::IsFiniteVec3(Target.TargetModelPosition) || !core::IsFiniteVec3(Target.PoleVectorModelDirection) ||
        JointCount == 0 || InOutLocalPoses.size() < JointCount) {
        return false;
    }
    if (Target.RootJointIndex < 0 || Target.MidJointIndex < 0 || Target.EndJointIndex < 0 ||
        std::cmp_greater_equal(Target.RootJointIndex, JointCount) ||
        std::cmp_greater_equal(Target.MidJointIndex, JointCount) ||
        std::cmp_greater_equal(Target.EndJointIndex, JointCount)) {
        return false;
    }

    const auto RootIndex = static_cast<usize>(Target.RootJointIndex);
    const auto MidIndex = static_cast<usize>(Target.MidJointIndex);
    const auto EndIndex = static_cast<usize>(Target.EndJointIndex);
    std::vector<u8> OwnVisitScratch;
    std::vector<u8>& VisitScratch = OptionalVisitScratch != nullptr ? *OptionalVisitScratch : OwnVisitScratch;
    SkeletonPoseEdit Pose(Skeleton, InOutLocalPoses, InOutModelMatrices, InOutSkinningMatrices, VisitScratch);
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
        return false;
    }

    const f32 MinReach = std::abs(LengthAb - LengthBc) + 1e-3f;
    const f32 MaxReach = std::max(MinReach, (LengthAb + LengthBc) - 1e-3f);
    const f32 ReachedDistance = std::clamp(TargetDistance, MinReach, MaxReach);
    const f32 BendRad =
        InteriorAngleRad(LengthAb, LengthBc, LengthAc) - InteriorAngleRad(LengthAb, LengthBc, ReachedDistance);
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
    return true;
}

bool SolveLookAtIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    const LookAtIkTarget& Target,
    std::vector<u8>* OptionalVisitScratch
) {
    const usize JointCount = Skeleton.Joints.size();
    if (!Target.Enabled || !std::isfinite(Target.Weight) || Target.Weight <= 1e-4f ||
        !core::IsFiniteVec3(Target.TargetModelPosition) || Target.HeadJointIndex < 0 ||
        std::cmp_greater_equal(Target.HeadJointIndex, JointCount) || InOutLocalPoses.size() < JointCount) {
        return false;
    }

    std::vector<u8> OwnVisitScratch;
    std::vector<u8>& VisitScratch = OptionalVisitScratch != nullptr ? *OptionalVisitScratch : OwnVisitScratch;
    SkeletonPoseEdit Pose(Skeleton, InOutLocalPoses, InOutModelMatrices, InOutSkinningMatrices, VisitScratch);
    const auto HeadIndex = static_cast<usize>(Target.HeadJointIndex);
    const core::Vec3 ToTarget = Target.TargetModelPosition - Pose.ModelPosition(HeadIndex);
    const f32 Distance = glm::length(ToTarget);
    if (!std::isfinite(Distance) || Distance <= 0.05f) {
        return false;
    }
    const LookAtAim Aim = FindLookAtAim(Target, ToTarget / Distance);
    if (Aim.Weight <= 1e-4f) {
        return false;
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
    return true;
}

}  // namespace plana::anim
