#include "plana/anim/TwoBoneIk.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace plana::anim {

namespace {

[[nodiscard]] core::Quat SafeRotationBetweenVectors(const core::Vec3& FromDir,
                                                    const core::Vec3& ToDir) noexcept {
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
    core::Vec3 Col1{Mat[1]};
    core::Vec3 Col2{Mat[2]};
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

[[nodiscard]] core::Quat ShortestArcSlerp(const core::Quat& Qa, const core::Quat& Qb,
                                          f32 Alpha) noexcept {
    const f32 Clamped = std::clamp(Alpha, 0.0f, 1.0f);
    const core::Quat SafeB = (glm::dot(Qa, Qb) < 0.0f) ? -Qb : Qb;
    return glm::normalize(glm::slerp(Qa, SafeB, Clamped));
}

}  // namespace

void ComputeModelAndSkinningMatrices(const asset::SkeletonAssetData& Skeleton,
                                     std::span<const JointLocalTransform> LocalPoses,
                                     std::vector<core::Mat4>& OutModelMatrices,
                                     std::vector<core::Mat4>& OutSkinningMatrices) {
    const usize JointCount = Skeleton.Joints.size();
    OutModelMatrices.assign(JointCount, core::Mat4{1.0f});
    OutSkinningMatrices.assign(JointCount, core::Mat4{1.0f});
    if (JointCount == 0 || LocalPoses.size() < JointCount) {
        return;
    }

    std::vector<u8> State(JointCount, 0u);  // 0=unvisited, 1=visiting, 2=done
    auto EvaluateJoint = [&](auto&& Self, usize JIdx) -> void {
        if (State[JIdx] == 2u) {
            return;
        }
        if (State[JIdx] == 1u) {
            OutModelMatrices[JIdx] = LocalPoses[JIdx].ToMatrix();
            State[JIdx] = 2u;
            return;
        }
        State[JIdx] = 1u;
        const i32 ParentIdx = Skeleton.Joints[JIdx].ParentIndex;
        const core::Mat4 LocalMat = LocalPoses[JIdx].ToMatrix();
        if (ParentIdx >= 0 && std::cmp_less(ParentIdx, JointCount)) {
            Self(Self, static_cast<usize>(ParentIdx));
            OutModelMatrices[JIdx] = OutModelMatrices[static_cast<usize>(ParentIdx)] * LocalMat;
        } else {
            OutModelMatrices[JIdx] = LocalMat;
        }
        State[JIdx] = 2u;
    };

    for (usize JIdx = 0; JIdx < JointCount; ++JIdx) {
        EvaluateJoint(EvaluateJoint, JIdx);
        OutSkinningMatrices[JIdx] =
            OutModelMatrices[JIdx] * Skeleton.Joints[JIdx].InverseBindMatrix;
    }
}

bool SolveTwoBoneIk(const asset::SkeletonAssetData& Skeleton,
                    std::vector<JointLocalTransform>& InOutLocalPoses,
                    std::vector<core::Mat4>& InOutModelMatrices,
                    std::vector<core::Mat4>& InOutSkinningMatrices, const TwoBoneIkTarget& Target) {
    const usize JointCount = Skeleton.Joints.size();
    if (!Target.Enabled || Target.Weight <= 1e-4f || JointCount == 0 ||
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
        ComputeModelAndSkinningMatrices(Skeleton, InOutLocalPoses, InOutModelMatrices,
                                        InOutSkinningMatrices);
    }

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
    // Around BendAxisModel = (PosB - PosA) x (PosC - PosB), a positive rotation increases the
    // exterior bend deflection and decreases the interior angle gamma, so DeltaBendAngle is
    // gamma_curr - gamma_desired.
    const f32 CosCurrInterior = std::clamp(
        (LenAb * LenAb + LenBc * LenBc - CurrentAcLen * CurrentAcLen) / (2.0f * LenAb * LenBc),
        -1.0f, 1.0f);
    const f32 CosDesiredInterior = std::clamp(
        (LenAb * LenAb + LenBc * LenBc - ClampedDist * ClampedDist) / (2.0f * LenAb * LenBc), -1.0f,
        1.0f);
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
    const core::Quat DesiredMidLocal =
        glm::normalize(InOutLocalPoses[MidIdx].Rotation * MidDeltaLocal);
    InOutLocalPoses[MidIdx].Rotation =
        ShortestArcSlerp(InOutLocalPoses[MidIdx].Rotation, DesiredMidLocal, Target.Weight);

    ComputeModelAndSkinningMatrices(Skeleton, InOutLocalPoses, InOutModelMatrices,
                                    InOutSkinningMatrices);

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
        const f32 TwistAngle = std::atan2(glm::dot(UnitTarget, glm::cross(NormKnee, NormPole)),
                                          std::clamp(glm::dot(NormKnee, NormPole), -1.0f, 1.0f));
        PoleTwistModel = glm::angleAxis(TwistAngle, UnitTarget);
    }

    const i32 RootParent = Skeleton.Joints[RootIdx].ParentIndex;
    const core::Quat ParentModelRot =
        (RootParent >= 0 && std::cmp_less(RootParent, JointCount))
            ? ExtractModelRotation(InOutModelMatrices[static_cast<usize>(RootParent)])
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};

    const core::Quat CurrRootModelRot = ExtractModelRotation(InOutModelMatrices[RootIdx]);
    const core::Quat TargetRootModelRot =
        glm::normalize(PoleTwistModel * SwingModel * CurrRootModelRot);
    const core::Quat DesiredRootLocal =
        glm::normalize(glm::inverse(ParentModelRot) * TargetRootModelRot);

    InOutLocalPoses[RootIdx].Rotation =
        ShortestArcSlerp(InOutLocalPoses[RootIdx].Rotation, DesiredRootLocal, Target.Weight);

    ComputeModelAndSkinningMatrices(Skeleton, InOutLocalPoses, InOutModelMatrices,
                                    InOutSkinningMatrices);
    return true;
}

}  // namespace plana::anim
