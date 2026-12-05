#include "plana/anim/TwoBoneIk.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace plana::anim {

namespace {

[[nodiscard]] bool IsFiniteVec3(const core::Vec3& V) noexcept {
    return std::isfinite(V.x) && std::isfinite(V.y) && std::isfinite(V.z);
}

[[nodiscard]] core::Quat ComputeBindModelRotation(const asset::SkeletonAssetData& Skeleton, usize JointIndex) noexcept {
    const usize JointCount = Skeleton.Joints.size();
    if (JointIndex >= JointCount) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Quat ModelRotation = Skeleton.Joints[JointIndex].BindRotation;
    i32 ParentIndex = Skeleton.Joints[JointIndex].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIndex >= 0 && std::cmp_less(ParentIndex, JointCount) && GuardHops < JointCount) {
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
    const core::Vec3 U = FromDirection / std::sqrt(FromLengthSquared);
    const core::Vec3 V = ToDirection / std::sqrt(ToLengthSquared);
    const f32 CosTheta = glm::dot(U, V);
    // The half-way form below stays exact for tiny angles (no dead zone: a 0.25 degree swing still moves a 0.8 m
    // leg's foot by 3.5 mm, which a pinned foot would show as sliding); only opposite vectors need a picked axis.
    if (CosTheta <= -0.99999f) {
        core::Vec3 Orthogonal = glm::cross(core::Vec3{1.0f, 0.0f, 0.0f}, U);
        if (glm::dot(Orthogonal, Orthogonal) < 1e-6f) {
            Orthogonal = glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, U);
        }
        Orthogonal = glm::normalize(Orthogonal);
        return core::Quat{0.0f, Orthogonal.x, Orthogonal.y, Orthogonal.z};
    }
    const core::Vec3 Axis = glm::cross(U, V);
    return glm::normalize(core::Quat{1.0f + CosTheta, Axis.x, Axis.y, Axis.z});
}

void RecomputeMatricesWithOptionalScratch(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices,
    std::vector<u8>* OptionalScratch
) {
    if (OptionalScratch != nullptr) {
        ComputeModelAndSkinningMatrices(Skeleton, LocalPoses, OutModelMatrices, OutSkinningMatrices, *OptionalScratch);
    } else {
        ComputeModelAndSkinningMatrices(Skeleton, LocalPoses, OutModelMatrices, OutSkinningMatrices);
    }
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

    ScratchVisitState.assign(JointCount, 0u);  // 0=unvisited, 1=visiting, 2=done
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
        if (ParentIndex >= 0 && std::cmp_less(ParentIndex, JointCount)) {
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
        !IsFiniteVec3(Target.TargetModelPosition) || !IsFiniteVec3(Target.PoleVectorModelDirection) ||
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

    if (InOutModelMatrices.size() < JointCount) {
        RecomputeMatricesWithOptionalScratch(
            Skeleton,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            OptionalVisitScratch
        );
    }

    // Preserve pre-IK model-space rotation of EndJoint so ankle alignment tilts relative to the
    // animated foot orientation rather than compounding calf knee-bend pitch!
    const core::Quat PreIkEndModelRotation = core::ExtractRotation(InOutModelMatrices[EndIndex]);

    const core::Vec3 PositionA{InOutModelMatrices[RootIndex][3]};
    const core::Vec3 PositionB{InOutModelMatrices[MidIndex][3]};
    const core::Vec3 PositionC{InOutModelMatrices[EndIndex][3]};

    const f32 LengthAb = glm::length(PositionB - PositionA);
    const f32 LengthBc = glm::length(PositionC - PositionB);
    if (LengthAb <= 1e-4f || LengthBc <= 1e-4f) {
        return false;
    }

    const core::Vec3 ToTarget = Target.TargetModelPosition - PositionA;
    const f32 RawTargetDistance = glm::length(ToTarget);
    if (RawTargetDistance <= 1e-4f) {
        return false;
    }

    const f32 MinReach = std::abs(LengthAb - LengthBc) + 1e-3f;
    const f32 MaxReach = (LengthAb + LengthBc) - 1e-3f;
    const f32 ClampedDistance = std::clamp(RawTargetDistance, MinReach, std::max(MinReach, MaxReach));

    const core::Vec3 CurrentAc = PositionC - PositionA;
    const f32 CurrentAcLength = glm::length(CurrentAc);
    if (CurrentAcLength <= 1e-4f) {
        return false;
    }

    // 1. Bend MidJoint so |C - A| matches ClampedDistance via law of cosines.
    const f32 CosCurrentInterior = std::clamp(
        (LengthAb * LengthAb + LengthBc * LengthBc - CurrentAcLength * CurrentAcLength) / (2.0f * LengthAb * LengthBc),
        -1.0f,
        1.0f
    );
    const f32 CosDesiredInterior = std::clamp(
        (LengthAb * LengthAb + LengthBc * LengthBc - ClampedDistance * ClampedDistance) / (2.0f * LengthAb * LengthBc),
        -1.0f,
        1.0f
    );
    const f32 DeltaBendAngle = std::acos(CosCurrentInterior) - std::acos(CosDesiredInterior);

    core::Vec3 BendAxisModel = glm::cross(PositionB - PositionA, PositionC - PositionB);
    if (glm::dot(BendAxisModel, BendAxisModel) < 1e-6f) {
        BendAxisModel = glm::cross(Target.PoleVectorModelDirection, ToTarget);
        if (glm::dot(BendAxisModel, BendAxisModel) < 1e-6f) {
            BendAxisModel = core::Vec3{1.0f, 0.0f, 0.0f};
        }
    }
    BendAxisModel = glm::normalize(BendAxisModel);

    const core::Quat MidModelRotation = core::ExtractRotation(InOutModelMatrices[MidIndex]);
    const core::Vec3 BendAxisLocal = glm::inverse(MidModelRotation) * BendAxisModel;
    const core::Quat MidDeltaLocal = glm::angleAxis(DeltaBendAngle, BendAxisLocal);
    const core::Quat DesiredMidLocal = glm::normalize(InOutLocalPoses[MidIndex].Rotation * MidDeltaLocal);
    InOutLocalPoses[MidIndex].Rotation =
        core::SlerpShortest(InOutLocalPoses[MidIndex].Rotation, DesiredMidLocal, Target.Weight);

    RecomputeMatricesWithOptionalScratch(
        Skeleton,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        OptionalVisitScratch
    );

    // 2. Swing RootJoint so updated A->C aligns with A->TargetModelPosition, then twist around A->Target
    // so the mid-joint (knee/elbow) aligns with PoleVectorModelDirection.
    const core::Vec3 PostBendB{InOutModelMatrices[MidIndex][3]};
    const core::Vec3 PostBendC{InOutModelMatrices[EndIndex][3]};
    const core::Quat SwingModel = SafeRotationBetweenVectors(PostBendC - PositionA, ToTarget);

    core::Quat PoleTwistModel{1.0f, 0.0f, 0.0f, 0.0f};
    const core::Vec3 UnitTarget = ToTarget / RawTargetDistance;
    const core::Vec3 SwungAb = SwingModel * (PostBendB - PositionA);
    const core::Vec3 ProjectedKnee = SwungAb - UnitTarget * glm::dot(SwungAb, UnitTarget);
    const core::Vec3 ProjectedPole =
        Target.PoleVectorModelDirection - UnitTarget * glm::dot(Target.PoleVectorModelDirection, UnitTarget);
    if (glm::dot(ProjectedKnee, ProjectedKnee) > 1e-6f && glm::dot(ProjectedPole, ProjectedPole) > 1e-6f) {
        const core::Vec3 NormalizedKnee = glm::normalize(ProjectedKnee);
        const core::Vec3 NormalizedPole = glm::normalize(ProjectedPole);
        const f32 TwistAngle = std::atan2(
            glm::dot(UnitTarget, glm::cross(NormalizedKnee, NormalizedPole)),
            std::clamp(glm::dot(NormalizedKnee, NormalizedPole), -1.0f, 1.0f)
        );
        PoleTwistModel = glm::angleAxis(TwistAngle, UnitTarget);
    }

    const i32 RootParent = Skeleton.Joints[RootIndex].ParentIndex;
    const core::Quat ParentModelRotation = (RootParent >= 0 && std::cmp_less(RootParent, JointCount))
        ? core::ExtractRotation(InOutModelMatrices[static_cast<usize>(RootParent)])
        : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};

    const core::Quat CurrentRootModelRotation = core::ExtractRotation(InOutModelMatrices[RootIndex]);
    const core::Quat TargetRootModelRotation = glm::normalize(PoleTwistModel * SwingModel * CurrentRootModelRotation);
    const core::Quat DesiredRootLocal = glm::normalize(glm::inverse(ParentModelRotation) * TargetRootModelRotation);

    InOutLocalPoses[RootIndex].Rotation =
        core::SlerpShortest(InOutLocalPoses[RootIndex].Rotation, DesiredRootLocal, Target.Weight);

    RecomputeMatricesWithOptionalScratch(
        Skeleton,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        OptionalVisitScratch
    );

    // 3. Optional EndJoint alignment (ankle pitch/roll to ground normal or hand grip rotation).
    if (Target.AlignEndNormal || (Target.OverrideEndModelRotation && Target.EndRotationWeight > 1e-4f)) {
        const i32 EndParent = Skeleton.Joints[EndIndex].ParentIndex;
        const core::Quat EndParentModelRotation = (EndParent >= 0 && std::cmp_less(EndParent, JointCount))
            ? core::ExtractRotation(InOutModelMatrices[static_cast<usize>(EndParent)])
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};

        core::Quat DesiredEndModelRotation = PreIkEndModelRotation;
        f32 AlignWeight = Target.Weight;

        if (Target.OverrideEndModelRotation && Target.EndRotationWeight > 1e-4f) {
            DesiredEndModelRotation = Target.TargetEndModelRotation;
            AlignWeight = std::clamp(Target.Weight * Target.EndRotationWeight, 0.0f, 1.0f);
        } else if (Target.AlignEndNormal) {
            const core::Vec3 UpAxis{0.0f, 1.0f, 0.0f};
            const f32 NLengthSquared = glm::dot(Target.TargetEndModelNormal, Target.TargetEndModelNormal);
            if (NLengthSquared > 1e-6f) {
                core::Vec3 ClampedN = Target.TargetEndModelNormal / std::sqrt(NLengthSquared);
                const f32 CosTilt = std::clamp(glm::dot(UpAxis, ClampedN), -1.0f, 1.0f);
                const f32 TiltAngle = std::acos(CosTilt);
                const f32 MaxTilt = std::clamp(Target.MaxEndTiltRad, 0.0f, 1.25f);
                core::Quat SlopeTilt{1.0f, 0.0f, 0.0f, 0.0f};
                if (TiltAngle > 1e-4f) {
                    const core::Vec3 TiltAxis = glm::cross(UpAxis, ClampedN);
                    if (glm::dot(TiltAxis, TiltAxis) > 1e-8f) {
                        SlopeTilt = glm::angleAxis(std::min(TiltAngle, MaxTilt), glm::normalize(TiltAxis));
                    }
                }
                DesiredEndModelRotation = glm::normalize(SlopeTilt * PreIkEndModelRotation);
            }
        }

        const core::Quat DesiredEndLocal =
            glm::normalize(glm::inverse(EndParentModelRotation) * DesiredEndModelRotation);
        InOutLocalPoses[EndIndex].Rotation =
            core::SlerpShortest(InOutLocalPoses[EndIndex].Rotation, DesiredEndLocal, AlignWeight);

        RecomputeMatricesWithOptionalScratch(
            Skeleton,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            OptionalVisitScratch
        );
    }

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
        !IsFiniteVec3(Target.TargetModelPosition) || Target.HeadJointIndex < 0 ||
        std::cmp_greater_equal(Target.HeadJointIndex, JointCount) || InOutLocalPoses.size() < JointCount) {
        return false;
    }

    if (InOutModelMatrices.size() < JointCount) {
        RecomputeMatricesWithOptionalScratch(
            Skeleton,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            OptionalVisitScratch
        );
    }

    const auto HeadIndex = static_cast<usize>(Target.HeadJointIndex);
    const core::Vec3 HeadPosition{InOutModelMatrices[HeadIndex][3]};
    const core::Vec3 ToTarget = Target.TargetModelPosition - HeadPosition;
    const f32 Distance = glm::length(ToTarget);
    if (!std::isfinite(Distance) || Distance <= 0.05f) {
        return false;
    }

    // Character faces +Z in model space; decompose desired look direction into clamped yaw/pitch.
    const core::Vec3 Direction = ToTarget / Distance;
    const f32 RawYaw = std::atan2(Direction.x, Direction.z);
    const f32 HorizontalLength = std::sqrt(Direction.x * Direction.x + Direction.z * Direction.z);
    const f32 RawPitch = -std::atan2(Direction.y, std::max(1e-4f, HorizontalLength));

    const f32 SafeMaxYaw = std::isfinite(Target.MaxYawRad) ? Target.MaxYawRad : LookAtIkTarget{}.MaxYawRad;
    const f32 SafeMaxPitch = std::isfinite(Target.MaxPitchRad) ? Target.MaxPitchRad : LookAtIkTarget{}.MaxPitchRad;
    const f32 MaxYaw = std::clamp(SafeMaxYaw, 0.05f, 2.4f);
    const f32 MaxPitch = std::clamp(SafeMaxPitch, 0.05f, 1.45f);

    // Smoothly attenuate weight when target moves behind the character's rear hemisphere.
    f32 RearFade = 1.0f;
    if (std::abs(RawYaw) > MaxYaw) {
        RearFade = std::clamp(1.0f - (std::abs(RawYaw) - MaxYaw) / 0.85f, 0.0f, 1.0f);
    }
    const f32 EffectiveWeight = std::clamp(Target.Weight * RearFade, 0.0f, 1.0f);
    if (EffectiveWeight <= 1e-4f) {
        return false;
    }

    const f32 ClampedYaw = std::clamp(RawYaw, -MaxYaw, MaxYaw);
    const f32 ClampedPitch = std::clamp(RawPitch, -MaxPitch, MaxPitch);

    // Compute aim delta relative to the animated head's current gaze orientation so clips with
    // pre-rotated heads converge onto ClampedYaw/ClampedPitch instead of overshooting!
    const core::Quat RefHeadModelRotation = Target.HasHeadTPoseModelRotation
        ? glm::normalize(Target.HeadTPoseModelRotation)
        : ComputeBindModelRotation(Skeleton, HeadIndex);
    const core::Quat InitialHeadModel = core::ExtractRotation(InOutModelMatrices[HeadIndex]);
    const core::Quat DesiredHeadSwing = glm::normalize(
        glm::angleAxis(ClampedYaw, core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::angleAxis(ClampedPitch, core::Vec3{1.0f, 0.0f, 0.0f})
    );
    const core::Quat TargetHeadModel = glm::normalize(DesiredHeadSwing * RefHeadModelRotation);
    core::Quat TotalAimDelta = glm::normalize(TargetHeadModel * glm::inverse(InitialHeadModel));
    if (TotalAimDelta.w < 0.0f) {
        TotalAimDelta = -TotalAimDelta;
    }
    const core::Quat IdentityQ{1.0f, 0.0f, 0.0f, 0.0f};

    auto ApplyModelAimDelta = [&](i32 JointIndex, f32 Share) {
        if (JointIndex < 0 || std::cmp_greater_equal(JointIndex, JointCount) || Share <= 1e-4f) {
            return;
        }
        const auto UIndex = static_cast<usize>(JointIndex);
        const f32 ScaledW = EffectiveWeight * Share;
        const core::Quat DeltaModel = core::SlerpShortest(IdentityQ, TotalAimDelta, ScaledW);

        const core::Quat CurrentModel = core::ExtractRotation(InOutModelMatrices[UIndex]);
        const i32 PIndex = Skeleton.Joints[UIndex].ParentIndex;
        const core::Quat ParentModel = (PIndex >= 0 && std::cmp_less(PIndex, JointCount))
            ? core::ExtractRotation(InOutModelMatrices[static_cast<usize>(PIndex)])
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Quat DesiredModel = glm::normalize(DeltaModel * CurrentModel);
        InOutLocalPoses[UIndex].Rotation = glm::normalize(glm::inverse(ParentModel) * DesiredModel);
        RecomputeMatricesWithOptionalScratch(
            Skeleton,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            OptionalVisitScratch
        );
    };

    const bool HasChest = Target.UpperChestJointIndex >= 0 && std::cmp_less(Target.UpperChestJointIndex, JointCount);
    const bool HasNeck = Target.NeckJointIndex >= 0 && std::cmp_less(Target.NeckJointIndex, JointCount);

    const f32 ChestShare = HasChest ? 0.15f : 0.0f;
    const f32 NeckShare = HasNeck ? 0.35f : 0.0f;
    const f32 HeadShare = 1.0f - (ChestShare + NeckShare);

    ApplyModelAimDelta(Target.UpperChestJointIndex, ChestShare);
    ApplyModelAimDelta(Target.NeckJointIndex, NeckShare);
    ApplyModelAimDelta(Target.HeadJointIndex, HeadShare);

    // Subtle residual eye convergence (up to 12 deg) when eye bones exist.
    const f32 EyeYaw = std::clamp(RawYaw - ClampedYaw, -0.21f, 0.21f);
    const f32 EyePitch = std::clamp(RawPitch - ClampedPitch, -0.18f, 0.18f);
    if (std::abs(EyeYaw) > 1e-3f || std::abs(EyePitch) > 1e-3f) {
        for (const i32 EyeIndex : {Target.LeftEyeJointIndex, Target.RightEyeJointIndex}) {
            if (EyeIndex >= 0 && std::cmp_less(EyeIndex, JointCount)) {
                const auto UEye = static_cast<usize>(EyeIndex);
                const core::Quat EyeDelta = glm::normalize(
                    glm::angleAxis(EyeYaw * EffectiveWeight, core::Vec3{0.0f, 1.0f, 0.0f}) *
                    glm::angleAxis(EyePitch * EffectiveWeight, core::Vec3{1.0f, 0.0f, 0.0f})
                );
                const core::Quat CurrentEyeModel = core::ExtractRotation(InOutModelMatrices[UEye]);
                const i32 EPIndex = Skeleton.Joints[UEye].ParentIndex;
                const core::Quat EParentModel = (EPIndex >= 0 && std::cmp_less(EPIndex, JointCount))
                    ? core::ExtractRotation(InOutModelMatrices[static_cast<usize>(EPIndex)])
                    : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                InOutLocalPoses[UEye].Rotation =
                    glm::normalize(glm::inverse(EParentModel) * EyeDelta * CurrentEyeModel);
            }
        }
        RecomputeMatricesWithOptionalScratch(
            Skeleton,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            OptionalVisitScratch
        );
    }

    return true;
}

}  // namespace plana::anim
