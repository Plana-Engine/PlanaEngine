#include <format>

#include "AnimationEvaluation.h"
#include "plana/core/StringId.h"

namespace plana::anim {

void ExtractRootMotion(
    EvaluationWorkItem& Item,
    f32 SafeDeltaSec,
    ResolvedClipRef& RootMotionClipRef,
    f32& RootPreviousEvaluationTime,
    f32& RootCurrentEvaluationTime,
    bool& RootLooping
) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    const f32 ClipDuration = std::max(0.0f, RootMotionClipRef.Clip->DurationSec);
    const core::Quat HipsTPoseRotation =
        State.Joints.HasHipsTPose ? State.Joints.HipsTPoseModelRotation : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    if (!State.RootYawBaseValid || !SameOwner(State.RootYawBaseClip, RootMotionClipRef.Clip) ||
        !SameOwner(State.RootYawBaseRigPair, RootMotionClipRef.RigPair)) {
        SampleResolvedClip(Skeleton, RootMotionClipRef, 0.0f, false, Scratch.PoseC, Scratch);
        State.RootYawBaseRad = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseC);
        State.RootYawBaseClip = RootMotionClipRef.Clip;
        State.RootYawBaseRigPair = RootMotionClipRef.RigPair;
        State.RootYawBaseValid = true;
    }
    const f32 YBase = State.RootYawBaseRad;
    const core::Vec3 UpAxis{0.0f, 1.0f, 0.0f};
    const auto RebaseSegment = [&](const core::Vec3& ClipDelta, f32 SegmentStartYaw) -> core::Vec3 {
        return glm::angleAxis(-core::WrapSignedRad(SegmentStartYaw - YBase), UpAxis) * ClipDelta;
    };

    core::Vec3 TotalDelta{0.0f, 0.0f, 0.0f};
    f32 TotalYawDelta = 0.0f;
    if (ClipDuration > 1e-4f && SafeDeltaSec > 0.0f) {
        if (RootLooping) {
            f32 T0 = std::fmod(RootPreviousEvaluationTime, ClipDuration);
            if (T0 < 0.0f) {
                T0 += ClipDuration;
            }
            f32 T1 = std::fmod(RootCurrentEvaluationTime, ClipDuration);
            if (T1 < 0.0f) {
                T1 += ClipDuration;
            }
            SampleResolvedClip(Skeleton, RootMotionClipRef, T0, false, Scratch.PoseA, Scratch);
            const core::Vec3 P0 = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseA);
            const f32 Y0 = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseA);
            if (T1 >= T0) {
                const core::Vec3 P1 =
                    ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Item.MeshRun->LocalPoses);
                const f32 Y1 =
                    ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Item.MeshRun->LocalPoses);
                TotalDelta = RebaseSegment(P1 - P0, Y0);
                TotalYawDelta = core::WrapSignedRad(Y1 - Y0);
            } else {
                SampleResolvedClip(Skeleton, RootMotionClipRef, ClipDuration, false, Scratch.PoseB, Scratch);
                SampleResolvedClip(Skeleton, RootMotionClipRef, 0.0f, false, Scratch.PoseC, Scratch);
                const core::Vec3 PEnd = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseB);
                const core::Vec3 PStart = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseC);
                const core::Vec3 P1 =
                    ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Item.MeshRun->LocalPoses);
                const f32 YEnd = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseB);
                const f32 YStart =
                    ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseC);
                const f32 Y1 =
                    ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Item.MeshRun->LocalPoses);
                const f32 TailYaw = core::WrapSignedRad(YEnd - Y0);
                const core::Vec3 TailDelta = RebaseSegment(PEnd - P0, Y0);
                const core::Vec3 HeadDelta = glm::angleAxis(TailYaw, UpAxis) * RebaseSegment(P1 - PStart, YStart);
                TotalDelta = TailDelta + HeadDelta;
                TotalYawDelta = TailYaw + core::WrapSignedRad(Y1 - YStart);
            }
        } else {
            const f32 T0 = std::clamp(RootPreviousEvaluationTime, 0.0f, ClipDuration);
            const f32 T1 = std::clamp(RootCurrentEvaluationTime, 0.0f, ClipDuration);
            if (T1 > T0) {
                SampleResolvedClip(Skeleton, RootMotionClipRef, T0, false, Scratch.PoseA, Scratch);
                const core::Vec3 P0 = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseA);
                const core::Vec3 P1 =
                    ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Item.MeshRun->LocalPoses);
                const f32 Y0 = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseA);
                const f32 Y1 =
                    ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Item.MeshRun->LocalPoses);
                TotalDelta = RebaseSegment(P1 - P0, Y0);
                TotalYawDelta = core::WrapSignedRad(Y1 - Y0);
            }
        }
    }
    Run.PendingRootMotion.Active = true;
    Run.PendingRootMotion.LocalTranslationDelta += core::Vec3{TotalDelta.x, 0.0f, TotalDelta.z};
    Run.PendingRootMotion.YawDeltaRad += TotalYawDelta;

    const usize HipsU = (State.Joints.Hips >= 0 && std::cmp_less(State.Joints.Hips, Skeleton.Joints.size()))
        ? static_cast<usize>(State.Joints.Hips)
        : (Skeleton.RootJointIndex < Skeleton.Joints.size() ? Skeleton.RootJointIndex : 0u);
    if (HipsU < Item.MeshRun->LocalPoses.size()) {
        const core::Vec3 CurrentHipsModel =
            ExtractHipsTranslationFromPose(Skeleton, static_cast<i32>(HipsU), Item.MeshRun->LocalPoses);
        const core::Vec3 BindHipsModel = ExtractHipsBindModelPosition(Skeleton, HipsU);
        const core::Vec3 LockModelDelta{
            BindHipsModel.x - CurrentHipsModel.x,
            0.0f,
            BindHipsModel.z - CurrentHipsModel.z,
        };
        Item.MeshRun->LocalPoses[HipsU].Translation +=
            ModelDeltaToJointLocalDelta(Skeleton, HipsU, Item.MeshRun->LocalPoses, LockModelDelta);

        if (ClipDuration > 1e-4f) {
            const f32 YCurrent =
                ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Item.MeshRun->LocalPoses);
            const f32 RelativeYaw = core::WrapSignedRad(YCurrent - YBase);
            if (std::abs(RelativeYaw) > 1e-4f) {
                core::Quat ParentRotation{1.0f, 0.0f, 0.0f, 0.0f};
                core::Vec3 UnusedScale{1.0f, 1.0f, 1.0f};
                EvaluateJointParentChain(Skeleton, HipsU, Item.MeshRun->LocalPoses, ParentRotation, UnusedScale);
                const core::Quat CurrentModelRotation =
                    glm::normalize(ParentRotation * Item.MeshRun->LocalPoses[HipsU].Rotation);
                const core::Quat LockedModelRotation =
                    glm::normalize(glm::angleAxis(-RelativeYaw, core::Vec3{0.0f, 1.0f, 0.0f}) * CurrentModelRotation);
                Item.MeshRun->LocalPoses[HipsU].Rotation =
                    glm::normalize(glm::inverse(ParentRotation) * LockedModelRotation);
            }
        }
    }
}

void ApplyUpperBodyLayer(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const core::StringId Action = Run.TargetUpperBodyAction;
    const f32 Weight = Run.TargetUpperBodyWeight;

    if (Action.IsEmpty() || Weight <= 1e-3f) {
        Run.ActiveUpperBodyAction = {};
        Run.UpperBodyTimeSec = 0.0f;
    } else if (Item.UpperLayerClip.Clip) {
        const f32 LayerDuration = std::max(0.0f, Item.UpperLayerClip.Clip->DurationSec);
        if (Action != Run.ActiveUpperBodyAction) {
            if (!Item.UpperLayerLooping && LayerDuration > 1e-4f && Run.UpperBodyTimeSec >= LayerDuration) {
                Run.UpperBodyTimeSec = 0.0f;
            }
            Run.ActiveUpperBodyAction = Action;
        }
        const f32 PreviousLayerTimeSec = Run.UpperBodyTimeSec;
        Run.UpperBodyTimeSec += SafeDeltaSec;
        if (Item.UpperLayerLooping && std::abs(Run.UpperBodyTimeSec) > 86400.0f) {
            Run.UpperBodyTimeSec = std::fmod(Run.UpperBodyTimeSec, 3600.0f);
        }
        BuildUpperBodyBoneMask(
            Skeleton,
            State.Avatar.get(),
            Item.UpperSpineFeather,
            Item.UpperChestFeather,
            Scratch.BoneMask
        );
        SampleResolvedClip(
            Skeleton,
            Item.UpperLayerClip,
            Run.UpperBodyTimeSec,
            Item.UpperLayerLooping,
            Scratch.PoseC,
            Scratch,
            nullptr
        );
        std::span<const JointLocalTransform> AdditiveRef{};
        if (Item.UpperLayerAdditive) {
            SampleResolvedClip(Skeleton, Item.UpperLayerClip, 0.0f, false, Scratch.PoseD, Scratch, nullptr);
            AdditiveRef = Scratch.PoseD;
        }
        ApplyUpperBodyLayerBlend(
            Skeleton,
            Scratch.PoseC,
            Scratch.BoneMask,
            Weight,
            Item.UpperLayerAdditive,
            Item.MeshRun->LocalPoses,
            AdditiveRef
        );
        if (!Item.UpperLayerLooping && SafeDeltaSec > 0.0f && LayerDuration > 1e-4f &&
            Run.UpperBodyTimeSec >= LayerDuration && PreviousLayerTimeSec < LayerDuration) {
            State.LocalNotifies.push_back(
                AnimationNotifyMessage{
                    .Source = {},
                    .EventName = core::StringId::FromText(std::format("UpperBodyFinished:{}", Action.GetText())),
                    .NormalizedPhase = 1.0f,
                    .LocomotionSpeedMps = Item.Input->LocomotionSpeedMps,
                }
            );
            if (Run.UpperBodyActionName == Action) {
                Run.UpperBodyActionName = {};
                Run.UpperBodyActionWeight = 0.0f;
                Run.UpperBodyTimeSec = 0.0f;
                Run.ActiveUpperBodyAction = {};
            }
        }
    }
}

namespace {

// Pelvis height compensation in model space (accounting for parent rot/scale), forward kinematics, then foot
// placement IK (outward knee pole swivel + ankle ground normal alignment, keeping authored swing-foot lift).
LocomotionJointIndices ToLocomotionJoints(const CachedHumanoidJoints& Joints) noexcept {
    return LocomotionJointIndices{
        .Hips = Joints.Hips,
        .Spine = Joints.Spine,
        .Chest = (Joints.Chest >= 0) ? Joints.Chest : Joints.UpperChest,
        .Neck = (Joints.Neck >= 0) ? Joints.Neck : Joints.Head,
        .LeftUpperArm = Joints.LeftUpperArm,
        .RightUpperArm = Joints.RightUpperArm,
        .LeftThigh = Joints.LeftThigh,
        .LeftCalf = Joints.LeftCalf,
        .LeftFoot = Joints.LeftFoot,
        .LeftToes = Joints.LeftToes,
        .RightThigh = Joints.RightThigh,
        .RightCalf = Joints.RightCalf,
        .RightFoot = Joints.RightFoot,
        .RightToes = Joints.RightToes,
    };
}

LocomotionFrameInfo MakeLocomotionFrame(const EvaluationWorkItem& Item) noexcept {
    const AnimatorComponent& Animation = *Item.Animator;
    const bool Advancing = Animation.Playing && std::isfinite(Item.EffectiveDeltaSec) && Item.EffectiveDeltaSec > 0.0f;
    return LocomotionFrameInfo{
        .EntityWorldPosition = Item.EntityWorldPosition,
        .EntityWorldRotation = Item.EntityWorldRotation,
        .EntityWorldScale = Item.EntityWorldScale,
        .DeltaSec = Advancing ? Item.EffectiveDeltaSec : 0.0f,
        .Grounded = Item.Carried->ActiveState == LocomotionAnimationState::Grounded &&
            Item.Carried->TargetState == LocomotionAnimationState::Grounded && !Item.ExternalDrive,
        .Crouching = Item.Input->Crouching,
        .UsesClipContacts = Item.Carried->PoseOutput.UsesClipContacts,
        .ClipContacts = Item.Carried->PoseOutput.ClipContacts,
        .PoseJumpCount = Item.Carried->PoseOutput.PoseJumpCount,
    };
}

void ApplyLocomotionLeanStep(EvaluationWorkItem& Item, core::Vec3& OutVelocityMps) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    core::Vec3 AccelerationMps2{0.0f};
    TrackLocomotionVelocity(Frame, Run.Locomotion, OutVelocityMps, AccelerationMps2);
    if (Item.Lean != nullptr && Item.Lean->Enabled) {
        LocomotionLeanComponent Lean = *Item.Lean;
        if (Run.PoseOutput.CapturedTurnLean) {
            Lean.BodyFraction = 0.0f;
        }
        ApplyLocomotionLean(
            *Item.Skeleton,
            ToLocomotionJoints(Item.State->Joints),
            Lean,
            Frame,
            OutVelocityMps,
            AccelerationMps2,
            Run.Locomotion,
            Item.MeshRun->LocalPoses
        );
    } else {
        Run.Locomotion.LeanRad = core::Vec2{0.0f, 0.0f};
        Run.Locomotion.ClimbVelocityMps = core::Vec3{0.0f};
        Run.Locomotion.LeanVelocityPerSec = core::Vec2{0.0f, 0.0f};
    }
}

void ApplyStrideWarpingStep(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    if (Item.StrideWarping == nullptr || !Item.StrideWarping->Enabled) {
        Run.Locomotion.StrideRatio = 1.0f;
        return;
    }
    core::Vec2 ClipDirection = Run.PoseOutput.ClipDirection;
    if (ClipDirection == core::Vec2{0.0f, 0.0f}) {
        const core::Vec3 Travel = glm::inverse(Item.EntityWorldRotation) * VelocityMps;
        const f32 SpeedMps = std::hypot(Travel.x, Travel.z);
        ClipDirection = SpeedMps > 1e-4f ? core::Vec2{Travel.x, Travel.z} / SpeedMps : core::YawForwardXz(0.0f);
    }
    ApplyStrideWarping(
        *Item.Skeleton,
        ToLocomotionJoints(Item.State->Joints),
        *Item.StrideWarping,
        MakeLocomotionFrame(Item),
        VelocityMps,
        ClipDirection * Run.PoseOutput.ClipSpeedMps,
        Run.Locomotion,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices,
        Item.MeshRun->SkinningMatrices,
        WorkerScratch().VisitState
    );
}

bool HasFootPlacement(const EvaluationWorkItem& Item) {
    return Item.FootComponent != nullptr && Item.FootRun != nullptr && Item.FootRun->Active &&
        Item.FootRun->Weight > 1e-3f;
}

void ApplyFootLockStep(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    if (Item.FootLock == nullptr || !Item.FootLock->Enabled) {
        Run.Locomotion.LeftFoot = FootLockFootState{};
        Run.Locomotion.RightFoot = FootLockFootState{};
        return;
    }
    LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    if (HasFootPlacement(Item) && Run.Locomotion.HasFootGround) {
        const f32 SoleM = std::max(0.0f, Item.FootComponent->SoleHeightM);
        for (usize Side = 0; Side < Frame.FootFloorM.size(); ++Side) {
            Frame.FootFloorM[Side] = Run.Locomotion.FootGroundM[Side] - SoleM;
        }
    }
    ApplyFootLock(
        *Item.Skeleton,
        ToLocomotionJoints(Item.State->Joints),
        *Item.FootLock,
        Frame,
        Run.Locomotion,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices,
        Item.MeshRun->SkinningMatrices,
        WorkerScratch().VisitState
    );
}

struct FootPlacementLeg {
    i32 Thigh = -1;
    i32 Calf = -1;
    i32 Foot = -1;
    core::Vec3 TargetModel{0.0f};
    core::Vec3 NormalModel{0.0f, 1.0f, 0.0f};
    f32 OutwardSign = 1.0f;
};

std::array<FootPlacementLeg, 2> FootPlacementLegs(const EvaluationWorkItem& Item) {
    const CachedHumanoidJoints& Joints = Item.State->Joints;
    const FootPlacementRuntimeComponent& Foot = *Item.FootRun;
    const std::array<f32, 2>& GroundM = Item.Carried->Locomotion.FootGroundM;
    return {{
        {.Thigh = Joints.LeftThigh,
         .Calf = Joints.LeftCalf,
         .Foot = Joints.LeftFoot,
         .TargetModel = {Foot.LeftFootTargetModelM.x, GroundM[0], Foot.LeftFootTargetModelM.z},
         .NormalModel = Foot.LeftFootModelNormal,
         .OutwardSign = 1.0f},
        {.Thigh = Joints.RightThigh,
         .Calf = Joints.RightCalf,
         .Foot = Joints.RightFoot,
         .TargetModel = {Foot.RightFootTargetModelM.x, GroundM[1], Foot.RightFootTargetModelM.z},
         .NormalModel = Foot.RightFootModelNormal,
         .OutwardSign = -1.0f},
    }};
}

void TrackFootGround(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    LocomotionAdjustmentState& State = Item.Carried->Locomotion;
    if (!HasFootPlacement(Item)) {
        State.HasFootGround = false;
        return;
    }
    const FootPlacementComponent& Settings = *Item.FootComponent;
    const std::array<f32, 2> TargetM{
        Item.FootRun->LeftFootTargetModelM.y,
        Item.FootRun->RightFootTargetModelM.y,
    };
    const f32 DeltaSec = MakeLocomotionFrame(Item).DeltaSec;
    const f32 RiseM = VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y));
    for (usize Foot = 0; Foot < TargetM.size(); ++Foot) {
        if (!State.HasFootGround) {
            State.FootGroundM[Foot] = TargetM[Foot];
            State.FootGroundVelocityMps[Foot] = 0.0f;
        } else if (DeltaSec > 0.0f) {
            core::Vec3 Offset{0.0f, State.FootGroundM[Foot] - RiseM - TargetM[Foot], 0.0f};
            const f32 ProbeStepM = TargetM[Foot] + RiseM - State.FootProbeM[Foot];
            if (std::abs(ProbeStepM) <= Settings.MaxSlopeProbeSpeedMps * DeltaSec) {
                Offset.y += ProbeStepM * (1.0f - std::exp2(-DeltaSec / Settings.SlopeHalfLifeSec));
            }
            core::Vec3 Velocity{0.0f, State.FootGroundVelocityMps[Foot], 0.0f};
            DecaySpring(Offset, Velocity, Settings.GroundHalfLifeSec, DeltaSec);
            State.FootGroundM[Foot] = TargetM[Foot] + Offset.y;
            State.FootGroundVelocityMps[Foot] = Velocity.y;
        }
        State.FootProbeM[Foot] = TargetM[Foot];
    }
    State.HasFootGround = true;
}

f32 PelvisReachOffsetM(const EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    const std::vector<core::Mat4>& Model = Item.MeshRun->ModelSpaceMatrices;
    const f32 SoleM = std::max(0.0f, Item.FootComponent->SoleHeightM);
    const core::Vec3 Travel = glm::inverse(Item.EntityWorldRotation) * VelocityMps;
    const f32 SpeedMps = std::hypot(Travel.x, Travel.z);
    f32 OffsetM = 0.0f;
    for (const FootPlacementLeg& Leg : FootPlacementLegs(Item)) {
        if (Leg.Thigh < 0 || Leg.Calf < 0 || Leg.Foot < 0 || std::cmp_greater_equal(Leg.Foot, Model.size())) {
            continue;
        }
        const core::Vec3 Thigh{Model[static_cast<usize>(Leg.Thigh)][3]};
        const core::Vec3 Calf{Model[static_cast<usize>(Leg.Calf)][3]};
        const core::Vec3 Foot{Model[static_cast<usize>(Leg.Foot)][3]};
        const f32 LengthM = glm::distance(Thigh, Calf) + glm::distance(Calf, Foot);
        const f32 ReachM = std::max(LengthM * Item.FootComponent->StraightLegRatio, glm::distance(Thigh, Foot));
        const f32 PlanarM = std::hypot(Foot.x - Thigh.x, Foot.z - Thigh.z);
        const f32 AnkleM = Leg.TargetModel.y + std::max(0.0f, Foot.y - SoleM);
        const f32 HighestThighM = AnkleM + std::sqrt(std::max(0.0f, ReachM * ReachM - PlanarM * PlanarM));
        const f32 BehindM = ((Thigh.x - Foot.x) * Travel.x + (Thigh.z - Foot.z) * Travel.z) / std::max(SpeedMps, 1e-3f);
        const f32 PushesOff = glm::smoothstep(0.0f, 0.25f, BehindM) * glm::smoothstep(0.2f, 1.0f, SpeedMps);
        OffsetM = std::min(OffsetM, (HighestThighM - Thigh.y) * (1.0f - PushesOff));
    }
    return OffsetM;
}

f32 PelvisGroundOffsetM(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    const FootPlacementComponent* Foot = Item.FootComponent;
    const FootPlacementRuntimeComponent* FootRun = Item.FootRun;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    if (Foot == nullptr || FootRun == nullptr || !std::isfinite(FootRun->PelvisHeightOffsetM)) {
        Run.Locomotion.PelvisOffsetM = 0.0f;
        Run.Locomotion.PelvisOffsetVelocityMps = 0.0f;
        Run.Locomotion.PelvisReachM = 0.0f;
        return 0.0f;
    }
    const f32 LowestM = -(Foot->MaxPelvisDropM + Foot->PelvisDropMarginM);
    const f32 HighestM = Foot->MaxPelvisRaiseM;
    f32 OffsetM = std::clamp(FootRun->PelvisHeightOffsetM, LowestM, HighestM);
    if (!HasFootPlacement(Item)) {
        Run.Locomotion.PelvisOffsetM = OffsetM;
        Run.Locomotion.PelvisOffsetVelocityMps = 0.0f;
        Run.Locomotion.PelvisReachM = OffsetM;
        return OffsetM;
    }
    if (OffsetM < -1e-4f) {
        ComputeModelAndSkinningMatrices(
            *Item.Skeleton,
            Item.MeshRun->LocalPoses,
            Item.MeshRun->ModelSpaceMatrices,
            Item.MeshRun->SkinningMatrices,
            WorkerScratch().VisitState
        );
        OffsetM = std::max(OffsetM, PelvisReachOffsetM(Item, VelocityMps));
    }
    const LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    const f32 DeltaSec = Frame.DeltaSec;
    if (DeltaSec > 0.0f) {
        const f32 Held = std::exp2(-DeltaSec / Foot->PelvisRiseHalfLifeSec);
        OffsetM = std::min(OffsetM, std::lerp(OffsetM, Run.Locomotion.PelvisReachM, Held));
        Run.Locomotion.PelvisReachM = OffsetM;
        const f32 RiseM =
            Frame.Grounded ? VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y)) : 0.0f;
        core::Vec3 Shown{0.0f, Run.Locomotion.PelvisOffsetM - RiseM, 0.0f};
        core::Vec3 Velocity{0.0f, Run.Locomotion.PelvisOffsetVelocityMps, 0.0f};
        DampSpring(Shown, Velocity, core::Vec3{0.0f, OffsetM, 0.0f}, Foot->PelvisHalfLifeSec, DeltaSec);
        Run.Locomotion.PelvisOffsetM = std::clamp(Shown.y, LowestM, HighestM);
        Run.Locomotion.PelvisOffsetVelocityMps = Velocity.y;
    }
    return Run.Locomotion.PelvisOffsetM;
}

void PlaceFoot(EvaluationWorkItem& Item, const FootPlacementLeg& Leg, f32 PelvisOffsetM) {
    SkinnedMeshRuntimeComponent& Shown = *Item.MeshRun;
    const FootPlacementComponent& Foot = *Item.FootComponent;
    if (Leg.Thigh < 0 || Leg.Calf < 0 || Leg.Foot < 0) {
        return;
    }
    core::Vec3 TargetPosition = Leg.TargetModel;
    if (std::cmp_less(Leg.Foot, Shown.ModelSpaceMatrices.size())) {
        const core::Vec4& AnimatedFoot = Shown.ModelSpaceMatrices[static_cast<usize>(Leg.Foot)][3];
        const f32 ClipSwingLift = std::max(0.0f, AnimatedFoot.y - PelvisOffsetM - Foot.SoleHeightM);
        TargetPosition = {AnimatedFoot.x, TargetPosition.y + ClipSwingLift, AnimatedFoot.z};
    }
    const f32 SwivelRad = core::ToRadians(Foot.KneeSwivelAngleDeg).Value;
    (void)SolveTwoBoneIk(
        *Item.Skeleton,
        Shown.LocalPoses,
        Shown.ModelSpaceMatrices,
        Shown.SkinningMatrices,
        TwoBoneIkTarget{
            .Enabled = true,
            .RootJointIndex = Leg.Thigh,
            .MidJointIndex = Leg.Calf,
            .EndJointIndex = Leg.Foot,
            .TargetModelPosition = TargetPosition,
            .PoleVectorModelDirection = (core::Axis::Forward * std::cos(SwivelRad)) -
                (core::Axis::Right * (std::sin(SwivelRad) * Leg.OutwardSign)),
            .Weight = Item.FootRun->Weight,
            .AlignEndNormal = true,
            .TargetEndModelNormal = Leg.NormalModel,
        },
        &WorkerScratch().VisitState
    );
}

}  // namespace

void ApplyLocomotionAdjustments(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    core::Vec3 VelocityMps{0.0f};
    ApplyLocomotionLeanStep(Item, VelocityMps);
    TrackFootGround(Item, VelocityMps);

    const f32 PelvisOffsetM = PelvisGroundOffsetM(Item, VelocityMps);
    if (std::abs(PelvisOffsetM) > 1e-4f && State.Joints.Hips >= 0 &&
        std::cmp_less(State.Joints.Hips, Item.MeshRun->LocalPoses.size())) {
        const auto HipsU = static_cast<usize>(State.Joints.Hips);
        Item.MeshRun->LocalPoses[HipsU].Translation += ModelDeltaToJointLocalDelta(
            Skeleton,
            HipsU,
            Item.MeshRun->LocalPoses,
            core::Vec3{0.0f, PelvisOffsetM, 0.0f}
        );
    }

    ComputeModelAndSkinningMatrices(
        Skeleton,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices,
        Item.MeshRun->SkinningMatrices,
        Scratch.VisitState
    );
    if (Item.Crouch != nullptr && Item.Crouch->Enabled) {
        ApplyCrouchPose(
            Skeleton,
            ToLocomotionJoints(State.Joints),
            *Item.Crouch,
            MakeLocomotionFrame(Item),
            Run.Locomotion,
            Item.MeshRun->LocalPoses,
            Item.MeshRun->ModelSpaceMatrices,
            Item.MeshRun->SkinningMatrices,
            Scratch.VisitState
        );
    }
    if (Item.Landing != nullptr && Item.Landing->Enabled) {
        ApplyLandingAbsorption(
            Skeleton,
            ToLocomotionJoints(State.Joints),
            *Item.Landing,
            MakeLocomotionFrame(Item),
            VelocityMps,
            Run.Locomotion,
            Item.MeshRun->LocalPoses,
            Item.MeshRun->ModelSpaceMatrices,
            Item.MeshRun->SkinningMatrices,
            Scratch.VisitState
        );
    }
    ApplyStrideWarpingStep(Item, VelocityMps);

    // Foot Placement IK (with outward knee pole swivel + ankle ground normal alignment,
    // preserving authored clip swing-foot lift above sole height during locomotion).
    if (HasFootPlacement(Item)) {
        for (const FootPlacementLeg& Leg : FootPlacementLegs(Item)) {
            PlaceFoot(Item, Leg, PelvisOffsetM);
        }
    }
    ApplyFootLockStep(Item);
}

void ApplyLookAtAndHandIk(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    SkinnedMeshRuntimeComponent& Shown = *Item.MeshRun;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    if (const LookAtIkComponent* LookAt = Item.LookAtComponent;
        LookAt != nullptr && LookAt->Enabled && LookAt->Weight > 1e-3f && State.Joints.Head >= 0) {
        const core::DVec3 WorldDelta = LookAt->TargetWorld.OffsetFrom(Item.EntityWorldPosition);
        const core::Vec3 RelativeWorld{
            static_cast<f32>(WorldDelta.x),
            static_cast<f32>(WorldDelta.y),
            static_cast<f32>(WorldDelta.z)
        };
        const core::Vec3 InverseScale{
            (std::abs(Item.EntityWorldScale.x) > 1e-4f) ? (1.0f / Item.EntityWorldScale.x) : 1.0f,
            (std::abs(Item.EntityWorldScale.y) > 1e-4f) ? (1.0f / Item.EntityWorldScale.y) : 1.0f,
            (std::abs(Item.EntityWorldScale.z) > 1e-4f) ? (1.0f / Item.EntityWorldScale.z) : 1.0f,
        };
        const core::Vec3 TargetModel = (glm::inverse(Item.EntityWorldRotation) * RelativeWorld) * InverseScale;

        (void)SolveLookAtIk(
            Skeleton,
            Shown.LocalPoses,
            Shown.ModelSpaceMatrices,
            Shown.SkinningMatrices,
            LookAtIkTarget{
                .Enabled = true,
                .UpperChestJointIndex = State.Joints.UpperChest,
                .NeckJointIndex = State.Joints.Neck,
                .HeadJointIndex = State.Joints.Head,
                .LeftEyeJointIndex = State.Joints.LeftEye,
                .RightEyeJointIndex = State.Joints.RightEye,
                .TargetModelPosition = TargetModel,
                .Weight = LookAt->Weight,
                .MaxYawRad = core::ToRadians(LookAt->MaxYawDeg).Value,
                .MaxPitchRad = core::ToRadians(LookAt->MaxPitchDeg).Value,
                .HasHeadTPoseModelRotation = State.Joints.HasHeadTPose,
                .HeadTPoseModelRotation = State.Joints.HeadTPoseModelRotation,
            },
            &Scratch.VisitState
        );
    }

    if (const HandIkComponent* Hand = Item.HandComponent; Hand != nullptr && Hand->Enabled && Hand->Weight > 1e-3f) {
        const f32 LPoleLength = glm::length(Hand->LeftPoleModelDirection);
        const core::Vec3 LPoleUnit = (LPoleLength > 1e-4f) ? (Hand->LeftPoleModelDirection / LPoleLength)
                                                           : glm::normalize(HandIkComponent{}.LeftPoleModelDirection);
        const f32 RPoleLength = glm::length(Hand->RightPoleModelDirection);
        const core::Vec3 RPoleUnit = (RPoleLength > 1e-4f) ? (Hand->RightPoleModelDirection / RPoleLength)
                                                           : glm::normalize(HandIkComponent{}.RightPoleModelDirection);

        if (State.Joints.LeftUpperArm >= 0 && State.Joints.LeftLowerArm >= 0 && State.Joints.LeftHand >= 0) {
            (void)SolveTwoBoneIk(
                Skeleton,
                Shown.LocalPoses,
                Shown.ModelSpaceMatrices,
                Shown.SkinningMatrices,
                TwoBoneIkTarget{
                    .Enabled = true,
                    .RootJointIndex = State.Joints.LeftUpperArm,
                    .MidJointIndex = State.Joints.LeftLowerArm,
                    .EndJointIndex = State.Joints.LeftHand,
                    .TargetModelPosition = Hand->LeftTargetModelM,
                    .PoleVectorModelDirection = LPoleUnit,
                    .Weight = Hand->Weight,
                },
                &Scratch.VisitState
            );
        }
        if (State.Joints.RightUpperArm >= 0 && State.Joints.RightLowerArm >= 0 && State.Joints.RightHand >= 0) {
            (void)SolveTwoBoneIk(
                Skeleton,
                Shown.LocalPoses,
                Shown.ModelSpaceMatrices,
                Shown.SkinningMatrices,
                TwoBoneIkTarget{
                    .Enabled = true,
                    .RootJointIndex = State.Joints.RightUpperArm,
                    .MidJointIndex = State.Joints.RightLowerArm,
                    .EndJointIndex = State.Joints.RightHand,
                    .TargetModelPosition = Hand->RightTargetModelM,
                    .PoleVectorModelDirection = RPoleUnit,
                    .Weight = Hand->Weight,
                },
                &Scratch.VisitState
            );
        }
    }
}

}  // namespace plana::anim
