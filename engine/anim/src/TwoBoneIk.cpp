#include "plana/anim/TwoBoneIk.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace plana::anim {

namespace {

[[nodiscard]] bool IsFiniteVec3(const core::Vec3& V) noexcept {
    return std::isfinite(V.x) && std::isfinite(V.y) && std::isfinite(V.z);
}

[[nodiscard]] core::Quat ComputeBindModelRotation(const asset::SkeletonAssetData& Skeleton, usize JointIdx) noexcept {
    const usize JointCount = Skeleton.Joints.size();
    if (JointIdx >= JointCount) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Quat ModelRot = Skeleton.Joints[JointIdx].BindRotation;
    i32 ParentIdx = Skeleton.Joints[JointIdx].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIdx >= 0 && std::cmp_less(ParentIdx, JointCount) && GuardHops < JointCount) {
        ModelRot = glm::normalize(Skeleton.Joints[static_cast<usize>(ParentIdx)].BindRotation * ModelRot);
        ParentIdx = Skeleton.Joints[static_cast<usize>(ParentIdx)].ParentIndex;
        ++GuardHops;
    }
    return ModelRot;
}

[[nodiscard]] core::Quat SafeRotationBetweenVectors(const core::Vec3& FromDir, const core::Vec3& ToDir) noexcept {
    const f32 FromLenSq = glm::dot(FromDir, FromDir);
    const f32 ToLenSq = glm::dot(ToDir, ToDir);
    if (FromLenSq <= 1e-10f || ToLenSq <= 1e-10f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const core::Vec3 U = FromDir / std::sqrt(FromLenSq);
    const core::Vec3 V = ToDir / std::sqrt(ToLenSq);
    const f32 CosTheta = glm::dot(U, V);
    if (CosTheta >= 0.99999f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (CosTheta <= -0.99999f) {
        core::Vec3 Ortho = glm::cross(core::Vec3{1.0f, 0.0f, 0.0f}, U);
        if (glm::dot(Ortho, Ortho) < 1e-6f) {
            Ortho = glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, U);
        }
        Ortho = glm::normalize(Ortho);
        return core::Quat{0.0f, Ortho.x, Ortho.y, Ortho.z};
    }
    const core::Vec3 Axis = glm::cross(U, V);
    return glm::normalize(core::Quat{1.0f + CosTheta, Axis.x, Axis.y, Axis.z});
}

[[nodiscard]] core::Quat ExtractModelRotation(const core::Mat4& Mat) noexcept {
    core::Vec3 Col0{Mat[0]};
    const core::Vec3 Col1{Mat[1]};
    const core::Vec3 Col2{Mat[2]};
    const f32 L0 = glm::length(Col0);
    const f32 L1 = glm::length(Col1);
    const f32 L2 = glm::length(Col2);
    if (L0 <= 1e-6f || L1 <= 1e-6f || L2 <= 1e-6f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Mat3 Rot3{Col0 / L0, Col1 / L1, Col2 / L2};
    if (glm::determinant(Rot3) < 0.0f) {
        Rot3[0] = -Rot3[0];
    }
    return glm::normalize(glm::quat_cast(Rot3));
}

[[nodiscard]] core::Quat ShortestArcSlerp(const core::Quat& Qa, const core::Quat& Qb, f32 Alpha) noexcept {
    const f32 Clamped = std::clamp(Alpha, 0.0f, 1.0f);
    const core::Quat SafeB = (glm::dot(Qa, Qb) < 0.0f) ? -Qb : Qb;
    return glm::normalize(glm::slerp(Qa, SafeB, Clamped));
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
    auto EvaluateJoint = [&](auto&& Self, usize JIdx) -> void {
        if (ScratchVisitState[JIdx] == 2u) {
            return;
        }
        if (ScratchVisitState[JIdx] == 1u) {
            OutModelMatrices[JIdx] = LocalPoses[JIdx].ToMatrix();
            ScratchVisitState[JIdx] = 2u;
            return;
        }
        ScratchVisitState[JIdx] = 1u;
        const i32 ParentIdx = Skeleton.Joints[JIdx].ParentIndex;
        const core::Mat4 LocalMat = LocalPoses[JIdx].ToMatrix();
        if (ParentIdx >= 0 && std::cmp_less(ParentIdx, JointCount)) {
            Self(Self, static_cast<usize>(ParentIdx));
            OutModelMatrices[JIdx] = OutModelMatrices[static_cast<usize>(ParentIdx)] * LocalMat;
        } else {
            OutModelMatrices[JIdx] = LocalMat;
        }
        ScratchVisitState[JIdx] = 2u;
    };

    for (usize JIdx = 0; JIdx < JointCount; ++JIdx) {
        EvaluateJoint(EvaluateJoint, JIdx);
        OutSkinningMatrices[JIdx] = OutModelMatrices[JIdx] * Skeleton.Joints[JIdx].InverseBindMatrix;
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
        !IsFiniteVec3(Target.TargetModelPos) || !IsFiniteVec3(Target.PoleVectorModelDir) || JointCount == 0 ||
        InOutLocalPoses.size() < JointCount) {
        return false;
    }
    if (Target.RootJointIndex < 0 || Target.MidJointIndex < 0 || Target.EndJointIndex < 0 ||
        std::cmp_greater_equal(Target.RootJointIndex, JointCount) ||
        std::cmp_greater_equal(Target.MidJointIndex, JointCount) ||
        std::cmp_greater_equal(Target.EndJointIndex, JointCount)) {
        return false;
    }

    const auto RootIdx = static_cast<usize>(Target.RootJointIndex);
    const auto MidIdx = static_cast<usize>(Target.MidJointIndex);
    const auto EndIdx = static_cast<usize>(Target.EndJointIndex);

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
    const core::Quat PreIkEndModelRot = ExtractModelRotation(InOutModelMatrices[EndIdx]);

    const core::Vec3 PosA{InOutModelMatrices[RootIdx][3]};
    const core::Vec3 PosB{InOutModelMatrices[MidIdx][3]};
    const core::Vec3 PosC{InOutModelMatrices[EndIdx][3]};

    const f32 LenAb = glm::length(PosB - PosA);
    const f32 LenBc = glm::length(PosC - PosB);
    if (LenAb <= 1e-4f || LenBc <= 1e-4f) {
        return false;
    }

    const core::Vec3 ToTarget = Target.TargetModelPos - PosA;
    const f32 RawTargetDist = glm::length(ToTarget);
    if (RawTargetDist <= 1e-4f) {
        return false;
    }

    const f32 MinReach = std::abs(LenAb - LenBc) + 1e-3f;
    const f32 MaxReach = (LenAb + LenBc) - 1e-3f;
    const f32 ClampedDist = std::clamp(RawTargetDist, MinReach, std::max(MinReach, MaxReach));

    const core::Vec3 CurrentAc = PosC - PosA;
    const f32 CurrentAcLen = glm::length(CurrentAc);
    if (CurrentAcLen <= 1e-4f) {
        return false;
    }

    // 1. Bend MidJoint so |C - A| matches ClampedDist via law of cosines.
    const f32 CosCurrInterior =
        std::clamp((LenAb * LenAb + LenBc * LenBc - CurrentAcLen * CurrentAcLen) / (2.0f * LenAb * LenBc), -1.0f, 1.0f);
    const f32 CosDesiredInterior =
        std::clamp((LenAb * LenAb + LenBc * LenBc - ClampedDist * ClampedDist) / (2.0f * LenAb * LenBc), -1.0f, 1.0f);
    const f32 DeltaBendAngle = std::acos(CosCurrInterior) - std::acos(CosDesiredInterior);

    core::Vec3 BendAxisModel = glm::cross(PosB - PosA, PosC - PosB);
    if (glm::dot(BendAxisModel, BendAxisModel) < 1e-6f) {
        BendAxisModel = glm::cross(Target.PoleVectorModelDir, ToTarget);
        if (glm::dot(BendAxisModel, BendAxisModel) < 1e-6f) {
            BendAxisModel = core::Vec3{1.0f, 0.0f, 0.0f};
        }
    }
    BendAxisModel = glm::normalize(BendAxisModel);

    const core::Quat MidModelRot = ExtractModelRotation(InOutModelMatrices[MidIdx]);
    const core::Vec3 BendAxisLocal = glm::inverse(MidModelRot) * BendAxisModel;
    const core::Quat MidDeltaLocal = glm::angleAxis(DeltaBendAngle, BendAxisLocal);
    const core::Quat DesiredMidLocal = glm::normalize(InOutLocalPoses[MidIdx].Rotation * MidDeltaLocal);
    InOutLocalPoses[MidIdx].Rotation =
        ShortestArcSlerp(InOutLocalPoses[MidIdx].Rotation, DesiredMidLocal, Target.Weight);

    RecomputeMatricesWithOptionalScratch(
        Skeleton,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        OptionalVisitScratch
    );

    // 2. Swing RootJoint so updated A->C aligns with A->TargetModelPos, then twist around A->Target
    // so the mid-joint (knee/elbow) aligns with PoleVectorModelDir.
    const core::Vec3 PostBendB{InOutModelMatrices[MidIdx][3]};
    const core::Vec3 PostBendC{InOutModelMatrices[EndIdx][3]};
    const core::Quat SwingModel = SafeRotationBetweenVectors(PostBendC - PosA, ToTarget);

    core::Quat PoleTwistModel{1.0f, 0.0f, 0.0f, 0.0f};
    const core::Vec3 UnitTarget = ToTarget / RawTargetDist;
    const core::Vec3 SwungAb = SwingModel * (PostBendB - PosA);
    const core::Vec3 ProjKnee = SwungAb - UnitTarget * glm::dot(SwungAb, UnitTarget);
    const core::Vec3 ProjPole =
        Target.PoleVectorModelDir - UnitTarget * glm::dot(Target.PoleVectorModelDir, UnitTarget);
    if (glm::dot(ProjKnee, ProjKnee) > 1e-6f && glm::dot(ProjPole, ProjPole) > 1e-6f) {
        const core::Vec3 NormKnee = glm::normalize(ProjKnee);
        const core::Vec3 NormPole = glm::normalize(ProjPole);
        const f32 TwistAngle = std::atan2(
            glm::dot(UnitTarget, glm::cross(NormKnee, NormPole)),
            std::clamp(glm::dot(NormKnee, NormPole), -1.0f, 1.0f)
        );
        PoleTwistModel = glm::angleAxis(TwistAngle, UnitTarget);
    }

    const i32 RootParent = Skeleton.Joints[RootIdx].ParentIndex;
    const core::Quat ParentModelRot = (RootParent >= 0 && std::cmp_less(RootParent, JointCount))
        ? ExtractModelRotation(InOutModelMatrices[static_cast<usize>(RootParent)])
        : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};

    const core::Quat CurrRootModelRot = ExtractModelRotation(InOutModelMatrices[RootIdx]);
    const core::Quat TargetRootModelRot = glm::normalize(PoleTwistModel * SwingModel * CurrRootModelRot);
    const core::Quat DesiredRootLocal = glm::normalize(glm::inverse(ParentModelRot) * TargetRootModelRot);

    InOutLocalPoses[RootIdx].Rotation =
        ShortestArcSlerp(InOutLocalPoses[RootIdx].Rotation, DesiredRootLocal, Target.Weight);

    RecomputeMatricesWithOptionalScratch(
        Skeleton,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        OptionalVisitScratch
    );

    // 3. Optional EndJoint alignment (ankle pitch/roll to ground normal or hand grip rotation).
    if (Target.AlignEndNormal || (Target.OverrideEndModelRotation && Target.EndRotationWeight > 1e-4f)) {
        const i32 EndParent = Skeleton.Joints[EndIdx].ParentIndex;
        const core::Quat EndParentModelRot = (EndParent >= 0 && std::cmp_less(EndParent, JointCount))
            ? ExtractModelRotation(InOutModelMatrices[static_cast<usize>(EndParent)])
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};

        core::Quat DesiredEndModelRot = PreIkEndModelRot;
        f32 AlignWeight = Target.Weight;

        if (Target.OverrideEndModelRotation && Target.EndRotationWeight > 1e-4f) {
            DesiredEndModelRot = Target.TargetEndModelRotation;
            AlignWeight = std::clamp(Target.Weight * Target.EndRotationWeight, 0.0f, 1.0f);
        } else if (Target.AlignEndNormal) {
            const core::Vec3 UpAxis{0.0f, 1.0f, 0.0f};
            const f32 NLenSq = glm::dot(Target.TargetEndModelNormal, Target.TargetEndModelNormal);
            if (NLenSq > 1e-6f) {
                core::Vec3 ClampedN = Target.TargetEndModelNormal / std::sqrt(NLenSq);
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
                DesiredEndModelRot = glm::normalize(SlopeTilt * PreIkEndModelRot);
            }
        }

        const core::Quat DesiredEndLocal = glm::normalize(glm::inverse(EndParentModelRot) * DesiredEndModelRot);
        InOutLocalPoses[EndIdx].Rotation =
            ShortestArcSlerp(InOutLocalPoses[EndIdx].Rotation, DesiredEndLocal, AlignWeight);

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
        !IsFiniteVec3(Target.TargetModelPos) || Target.HeadJointIndex < 0 ||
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

    const auto HeadIdx = static_cast<usize>(Target.HeadJointIndex);
    const core::Vec3 HeadPos{InOutModelMatrices[HeadIdx][3]};
    const core::Vec3 ToTarget = Target.TargetModelPos - HeadPos;
    const f32 Dist = glm::length(ToTarget);
    if (!std::isfinite(Dist) || Dist <= 0.05f) {
        return false;
    }

    // Character faces +Z in model space; decompose desired look direction into clamped yaw/pitch.
    const core::Vec3 Dir = ToTarget / Dist;
    const f32 RawYaw = std::atan2(Dir.x, Dir.z);
    const f32 HorizLen = std::sqrt(Dir.x * Dir.x + Dir.z * Dir.z);
    const f32 RawPitch = -std::atan2(Dir.y, std::max(1e-4f, HorizLen));

    const f32 SafeMaxYaw = std::isfinite(Target.MaxYawRad) ? Target.MaxYawRad : 1.308997f;
    const f32 SafeMaxPitch = std::isfinite(Target.MaxPitchRad) ? Target.MaxPitchRad : 0.872665f;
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
    const core::Quat RefHeadModelRot = Target.HasHeadTPoseModelRotation ? glm::normalize(Target.HeadTPoseModelRotation)
                                                                        : ComputeBindModelRotation(Skeleton, HeadIdx);
    const core::Quat InitialHeadModel = ExtractModelRotation(InOutModelMatrices[HeadIdx]);
    const core::Quat DesiredHeadSwing = glm::normalize(
        glm::angleAxis(ClampedYaw, core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::angleAxis(ClampedPitch, core::Vec3{1.0f, 0.0f, 0.0f})
    );
    const core::Quat TargetHeadModel = glm::normalize(DesiredHeadSwing * RefHeadModelRot);
    core::Quat TotalAimDelta = glm::normalize(TargetHeadModel * glm::inverse(InitialHeadModel));
    if (TotalAimDelta.w < 0.0f) {
        TotalAimDelta = -TotalAimDelta;
    }
    const core::Quat IdentityQ{1.0f, 0.0f, 0.0f, 0.0f};

    auto ApplyModelAimDelta = [&](i32 JointIdx, f32 Share) {
        if (JointIdx < 0 || std::cmp_greater_equal(JointIdx, JointCount) || Share <= 1e-4f) {
            return;
        }
        const auto UIdx = static_cast<usize>(JointIdx);
        const f32 ScaledW = EffectiveWeight * Share;
        const core::Quat DeltaModel = ShortestArcSlerp(IdentityQ, TotalAimDelta, ScaledW);

        const core::Quat CurrModel = ExtractModelRotation(InOutModelMatrices[UIdx]);
        const i32 PIdx = Skeleton.Joints[UIdx].ParentIndex;
        const core::Quat ParentModel = (PIdx >= 0 && std::cmp_less(PIdx, JointCount))
            ? ExtractModelRotation(InOutModelMatrices[static_cast<usize>(PIdx)])
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Quat DesiredModel = glm::normalize(DeltaModel * CurrModel);
        InOutLocalPoses[UIdx].Rotation = glm::normalize(glm::inverse(ParentModel) * DesiredModel);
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
        for (const i32 EyeIdx : {Target.LeftEyeJointIndex, Target.RightEyeJointIndex}) {
            if (EyeIdx >= 0 && std::cmp_less(EyeIdx, JointCount)) {
                const auto UEye = static_cast<usize>(EyeIdx);
                const core::Quat EyeDelta = glm::normalize(
                    glm::angleAxis(EyeYaw * EffectiveWeight, core::Vec3{0.0f, 1.0f, 0.0f}) *
                    glm::angleAxis(EyePitch * EffectiveWeight, core::Vec3{1.0f, 0.0f, 0.0f})
                );
                const core::Quat CurrEyeModel = ExtractModelRotation(InOutModelMatrices[UEye]);
                const i32 EPIdx = Skeleton.Joints[UEye].ParentIndex;
                const core::Quat EParentModel = (EPIdx >= 0 && std::cmp_less(EPIdx, JointCount))
                    ? ExtractModelRotation(InOutModelMatrices[static_cast<usize>(EPIdx)])
                    : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                InOutLocalPoses[UEye].Rotation = glm::normalize(glm::inverse(EParentModel) * EyeDelta * CurrEyeModel);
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
