#include "AnimationEvaluation.h"

namespace plana::anim {

// Extracts root motion translation + yaw deltas on Hips and locks the horizontal offset out of the visual pose.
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
    // Clip-start (t = 0) Hips yaw: the character root has already turned by every yaw delta
    // extracted since that point, so each sampled translation segment must be re-based from
    // the clip's authoring frame into the current (already rotated) character frame.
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
    // Clip-frame deltas are exact in the clip's authoring frame. At segment start the character
    // frame is already turned by (SegmentStartYaw - YBase) relative to that frame, so rotate back.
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
                // Loop wrap: [T0 -> End] continues the previous cycle, [Start -> T1] begins a new
                // cycle whose authoring frame is the old one turned by the full-cycle yaw.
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
                // The new cycle's authoring frame sits TailYaw ahead of this tick's character
                // frame (the tail turn is applied by the same root update).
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

// Upper-body masked or additive layer blend (e.g. waving / aiming / hit recoil while moving), including
// automatic action-change reset and one-shot completion.
void ApplyUpperBodyLayer(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const std::string& Action = Run.TargetUpperBodyAction;
    const f32 Weight = Run.TargetUpperBodyWeight;

    if (Action.empty() || Weight <= 1e-3f) {
        Run.ActiveUpperBodyAction.clear();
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
                    .EventName = "UpperBodyFinished:" + Action,
                    .NormalizedPhase = 1.0f,
                    .LocomotionSpeedMps = Item.Input->LocomotionSpeedMps,
                }
            );
            if (Run.UpperBodyActionName == Action) {
                // A one-shot ends; a layer the Animator keeps holds its last frame.
                Run.UpperBodyActionName.clear();
                Run.UpperBodyActionWeight = 0.0f;
                Run.UpperBodyTimeSec = 0.0f;
                Run.ActiveUpperBodyAction.clear();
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

// Lean (local pose only): runs before the model matrices of foot placement are built.
void ApplyLocomotionLeanStep(EvaluationWorkItem& Item, core::Vec3& OutVelocityMps) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    core::Vec3 AccelerationMps2{0.0f};
    TrackLocomotionVelocity(Frame, Run.Locomotion, OutVelocityMps, AccelerationMps2);
    if (Item.Lean != nullptr && Item.Lean->Enabled) {
        // Captured turns (motion matching) already lean the whole body into them.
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

// Stride warping: needs this tick's model matrices, runs before foot placement IK.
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

// Foot locking: after foot placement IK, so a pinned foot keeps this tick's ground height.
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

// One leg of the foot placement: which joints, and the ground the runtime probed under the foot.
struct FootPlacementLeg {
    i32 Thigh = -1;
    i32 Calf = -1;
    i32 Foot = -1;
    core::Vec3 TargetModel{0.0f};
    core::Vec3 NormalModel{0.0f, 1.0f, 0.0f};
    // +1 when the leg's outside is the character's left (-core::Axis::Right).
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
         .TargetModel = {Foot.LeftFootTargetModel.x, GroundM[0], Foot.LeftFootTargetModel.z},
         .NormalModel = Foot.LeftFootNormalModel,
         .OutwardSign = 1.0f},
        {.Thigh = Joints.RightThigh,
         .Calf = Joints.RightCalf,
         .Foot = Joints.RightFoot,
         .TargetModel = {Foot.RightFootTargetModel.x, GroundM[1], Foot.RightFootTargetModel.z},
         .NormalModel = Foot.RightFootNormalModel,
         .OutwardSign = -1.0f},
    }};
}

// Follows the probed ground under each foot. Ground that rises or falls smoothly (a slope) is followed almost at once;
// where the probe steps (a stair edge) the shown ground keeps its height and eases to the new one on a critically
// damped spring, so the foot moves up onto the next tread instead of snapping. The probe counts as a slope while it
// moves no faster than MaxSlopeProbeSpeedMps.
void TrackFootGround(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    constexpr f32 HalfLifeSec = 0.04f;
    constexpr f32 MaxSlopeProbeSpeedMps = 3.6f;
    constexpr f32 SlopeHalfLifeSec = 0.01f;
    LocomotionAdjustmentState& State = Item.Carried->Locomotion;
    if (!HasFootPlacement(Item)) {
        State.HasFootGround = false;
        return;
    }
    const std::array<f32, 2> TargetM{
        Item.FootRun->LeftFootTargetModel.y,
        Item.FootRun->RightFootTargetModel.y,
    };
    const f32 DeltaSec = MakeLocomotionFrame(Item).DeltaSec;
    const f32 RiseM = VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y));
    for (usize Foot = 0; Foot < TargetM.size(); ++Foot) {
        if (!State.HasFootGround) {
            State.FootGroundM[Foot] = TargetM[Foot];
            State.FootGroundVelocityMps[Foot] = 0.0f;
        } else if (DeltaSec > 0.0f) {
            // Offset of the shown ground from the probe, kept in place in the world when the probe steps.
            core::Vec3 Offset{0.0f, State.FootGroundM[Foot] - RiseM - TargetM[Foot], 0.0f};
            const f32 ProbeStepM = TargetM[Foot] + RiseM - State.FootProbeM[Foot];
            if (std::abs(ProbeStepM) <= MaxSlopeProbeSpeedMps * DeltaSec) {
                Offset.y += ProbeStepM * (1.0f - std::exp2(-DeltaSec / SlopeHalfLifeSec));
            }
            core::Vec3 Velocity{0.0f, State.FootGroundVelocityMps[Foot], 0.0f};
            DecaySpring(Offset, Velocity, HalfLifeSec, DeltaSec);
            State.FootGroundM[Foot] = TargetM[Foot] + Offset.y;
            State.FootGroundVelocityMps[Foot] = Velocity.y;
        }
        State.FootProbeM[Foot] = TargetM[Foot];
    }
    State.HasFootGround = true;
}

// How far the hips have to sink (<= 0) so both legs reach the ground under their feet without overstretching. A foot
// left behind while walking does not hold the hips down: it pushes off and leaves the ground.
f32 PelvisReachOffsetM(const EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    constexpr f32 StraightLeg = 0.975f;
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
        const f32 ReachM = std::max(LengthM * StraightLeg, glm::distance(Thigh, Foot));
        const f32 PlanarM = std::hypot(Foot.x - Thigh.x, Foot.z - Thigh.z);
        const f32 AnkleM = Leg.TargetModel.y + std::max(0.0f, Foot.y - SoleM);
        const f32 HighestThighM = AnkleM + std::sqrt(std::max(0.0f, ReachM * ReachM - PlanarM * PlanarM));
        const f32 BehindM = ((Thigh.x - Foot.x) * Travel.x + (Thigh.z - Foot.z) * Travel.z) / std::max(SpeedMps, 1e-3f);
        const f32 PushesOff = glm::smoothstep(0.0f, 0.25f, BehindM) * glm::smoothstep(0.2f, 1.0f, SpeedMps);
        OffsetM = std::min(OffsetM, (HighestThighM - Thigh.y) * (1.0f - PushesOff));
    }
    return OffsetM;
}

// Height the hips move by to follow uneven ground. The difference to the lowest ground is the limit, the reach of the
// legs decides, and the hips follow in the world: neither a stair edge nor the capsule's own steps make them jump.
f32 PelvisGroundOffsetM(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    constexpr f32 HalfLifeSec = 0.06f;
    const FootPlacementComponent* Foot = Item.FootComponent;
    const FootPlacementRuntimeComponent* FootRun = Item.FootRun;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    if (Foot == nullptr || FootRun == nullptr || !std::isfinite(FootRun->PelvisHeightOffsetM)) {
        Run.Locomotion.PelvisOffsetM = 0.0f;
        Run.Locomotion.PelvisOffsetVelocityMps = 0.0f;
        Run.Locomotion.PelvisReachM = 0.0f;
        return 0.0f;
    }
    const f32 LowestM = -(Foot->MaxPelvisDropM + 0.17f);
    const f32 HighestM = Foot->MaxPelvisRaiseM;
    f32 OffsetM = std::clamp(FootRun->PelvisHeightOffsetM, LowestM, HighestM);
    if (!HasFootPlacement(Item)) {
        Run.Locomotion.PelvisOffsetM = OffsetM;
        Run.Locomotion.PelvisOffsetVelocityMps = 0.0f;
        Run.Locomotion.PelvisReachM = OffsetM;
        return OffsetM;
    }
    if (OffsetM < -1e-4f) {
        // The reach is measured on this tick's clip pose.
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
        // The knee of the standing leg stays a little bent, so the hips rise less between the steps down a slope.
        constexpr f32 RiseHalfLifeSec = 0.12f;
        const f32 Held = std::exp2(-DeltaSec / RiseHalfLifeSec);
        OffsetM = std::min(OffsetM, std::lerp(OffsetM, Run.Locomotion.PelvisReachM, Held));
        Run.Locomotion.PelvisReachM = OffsetM;
        // The hips stay where they were in the world when the capsule steps, then follow on a critically damped
        // spring: their speed changes smoothly, so neither a stair nor the capsule's own step makes them jump. In the
        // air the capsule's rise and fall is the jump itself: the hips go with it.
        const f32 RiseM =
            Frame.Grounded ? VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y)) : 0.0f;
        core::Vec3 Shown{0.0f, Run.Locomotion.PelvisOffsetM - RiseM, 0.0f};
        core::Vec3 Velocity{0.0f, Run.Locomotion.PelvisOffsetVelocityMps, 0.0f};
        DampSpring(Shown, Velocity, core::Vec3{0.0f, OffsetM, 0.0f}, HalfLifeSec, DeltaSec);
        Run.Locomotion.PelvisOffsetM = std::clamp(Shown.y, LowestM, HighestM);
        Run.Locomotion.PelvisOffsetVelocityMps = Velocity.y;
    }
    return Run.Locomotion.PelvisOffsetM;
}

// Puts one foot on its ground, keeping the clip's swing lift and bending the knee outward.
void PlaceFoot(EvaluationWorkItem& Item, const FootPlacementLeg& Leg, f32 PelvisOffsetM) {
    SkinnedMeshRuntimeComponent& Shown = *Item.MeshRun;
    const FootPlacementComponent& Foot = *Item.FootComponent;
    if (Leg.Thigh < 0 || Leg.Calf < 0 || Leg.Foot < 0) {
        return;
    }
    core::Vec3 TargetPosition = Leg.TargetModel;
    if (std::cmp_less(Leg.Foot, Shown.ModelSpaceMatrices.size())) {
        // The probe only decides the height: the planar position follows this tick's animated foot (the probed one is
        // last tick's shown foot, and chasing it drags the foot behind the clip).
        const core::Vec4& AnimatedFoot = Shown.ModelSpaceMatrices[static_cast<usize>(Leg.Foot)][3];
        const f32 ClipSwingLift = std::max(0.0f, AnimatedFoot.y - PelvisOffsetM - Foot.SoleHeightM);
        TargetPosition = {AnimatedFoot.x, TargetPosition.y + ClipSwingLift, AnimatedFoot.z};
    }
    const f32 SwivelRad = core::ToRadians(Foot.KneeSwivelAngleDeg).Value;
    // A false return only means a limb joint is missing; the animated pose is then kept as is.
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

// Locomotion adjustments on top of the animated pose, in this order: lean, ground tracking, pelvis height, crouch,
// landing absorption, stride warping, foot placement IK, foot lock. Each step runs only when its component is enabled.
// Runs as the adjust stage (RunAdjustStage, PoseEvaluation.cpp).
void ApplyLocomotionAdjustments(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    // Foot placement targets come from FootPlacementRuntimeComponent, written by the runtime ground probe
    // (which also fades them out when the component is disabled, so they are applied regardless of Enabled).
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

// Look-At IK (LookAtIkComponent) and generic 2-bone hand IK (HandIkComponent).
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
        const f32 LPoleLength = glm::length(Hand->LeftPoleModel);
        const core::Vec3 LPoleUnit = (LPoleLength > 1e-4f) ? (Hand->LeftPoleModel / LPoleLength)
                                                           : glm::normalize(HandIkComponent{}.LeftPoleModel);
        const f32 RPoleLength = glm::length(Hand->RightPoleModel);
        const core::Vec3 RPoleUnit = (RPoleLength > 1e-4f) ? (Hand->RightPoleModel / RPoleLength)
                                                           : glm::normalize(HandIkComponent{}.RightPoleModel);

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
                    .TargetModelPosition = Hand->LeftTargetModel,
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
                    .TargetModelPosition = Hand->RightTargetModel,
                    .PoleVectorModelDirection = RPoleUnit,
                    .Weight = Hand->Weight,
                },
                &Scratch.VisitState
            );
        }
    }
}

}  // namespace plana::anim
