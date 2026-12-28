#include <algorithm>
#include <format>
#include <optional>
#include <span>

#include "AnimationEvaluation.h"
#include "plana/anim/FootPlacement.h"
#include "plana/core/StringId.h"

namespace plana::anim {

namespace {

struct HipsPose {
    core::Vec3 PositionM{0.0f};
    f32 YawRad = 0.0f;
};

[[nodiscard]] core::Quat HipsTPoseRotation(const AnimationCacheRuntimeComponent& Cache) {
    return Cache.Joints.HasHipsTPose ? Cache.Joints.HipsTPoseModelRotation : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
}

[[nodiscard]] HipsPose ReadHips(const EvaluationWorkItem& Item, std::span<const JointLocalTransform> Pose) {
    const AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    return HipsPose{
        .PositionM = ExtractHipsTranslationFromPose(*Item.Skeleton, Cache.Joints.Hips, Pose),
        .YawRad = ExtractHipsYawFromPose(*Item.Skeleton, Cache.Joints.Hips, HipsTPoseRotation(Cache), Pose),
    };
}

[[nodiscard]] HipsPose SampleHips(const EvaluationWorkItem& Item, const ResolvedClipRef& Clip, f32 TimeSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    SampleResolvedClip(*Item.Skeleton, Clip, TimeSec, false, Scratch.PoseA, Scratch);
    return ReadHips(Item, Scratch.PoseA);
}

[[nodiscard]] f32 FindClipStartYaw(EvaluationWorkItem& Item, const ResolvedClipRef& Clip) {
    AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    if (!Cache.RootYawBaseValid || !SameOwner(Cache.RootYawBaseClip, Clip.Clip) ||
        !SameOwner(Cache.RootYawBaseRigPair, Clip.RigPair)) {
        Cache.RootYawBaseRad = SampleHips(Item, Clip, 0.0f).YawRad;
        Cache.RootYawBaseClip = Clip.Clip;
        Cache.RootYawBaseRigPair = Clip.RigPair;
        Cache.RootYawBaseValid = true;
    }
    return Cache.RootYawBaseRad;
}

struct RootDelta {
    core::Vec3 TranslationM{0.0f};
    f32 YawRad = 0.0f;
};

[[nodiscard]] RootDelta DeltaBetween(const HipsPose& From, const HipsPose& To, f32 ClipStartYawRad) {
    const core::Quat ToClipStart = glm::angleAxis(-core::WrapSignedRad(From.YawRad - ClipStartYawRad), core::Axis::Up);
    return RootDelta{
        .TranslationM = ToClipStart * (To.PositionM - From.PositionM),
        .YawRad = core::WrapSignedRad(To.YawRad - From.YawRad),
    };
}

[[nodiscard]] f32 WrapClipTime(f32 TimeSec, f32 DurationSec) {
    const f32 Wrapped = std::fmod(TimeSec, DurationSec);
    return Wrapped < 0.0f ? Wrapped + DurationSec : Wrapped;
}

[[nodiscard]] RootDelta MeasureRootDelta(
    const EvaluationWorkItem& Item,
    const RootMotionSpan& Span,
    f32 DurationSec,
    f32 ClipStartYawRad
) {
    const HipsPose Now = ReadHips(Item, Item.MeshRun->LocalPoses);
    if (!Span.Looping) {
        const f32 From = std::clamp(Span.PreviousTimeSec, 0.0f, DurationSec);
        const f32 To = std::clamp(Span.CurrentTimeSec, 0.0f, DurationSec);
        return To > From ? DeltaBetween(SampleHips(Item, Span.Clip, From), Now, ClipStartYawRad) : RootDelta{};
    }
    const f32 From = WrapClipTime(Span.PreviousTimeSec, DurationSec);
    const f32 To = WrapClipTime(Span.CurrentTimeSec, DurationSec);
    const HipsPose Before = SampleHips(Item, Span.Clip, From);
    if (To >= From) {
        return DeltaBetween(Before, Now, ClipStartYawRad);
    }
    const RootDelta ToClipEnd = DeltaBetween(Before, SampleHips(Item, Span.Clip, DurationSec), ClipStartYawRad);
    const RootDelta FromClipStart = DeltaBetween(SampleHips(Item, Span.Clip, 0.0f), Now, ClipStartYawRad);
    return RootDelta{
        .TranslationM =
            ToClipEnd.TranslationM + glm::angleAxis(ToClipEnd.YawRad, core::Axis::Up) * FromClipStart.TranslationM,
        .YawRad = ToClipEnd.YawRad + FromClipStart.YawRad,
    };
}

void HoldHipsOverRoot(EvaluationWorkItem& Item, std::optional<f32> ClipStartYawRad) {
    const AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    std::vector<JointLocalTransform>& Pose = Item.MeshRun->LocalPoses;
    const usize RootJoint = Skeleton.RootJointIndex < Skeleton.Joints.size() ? Skeleton.RootJointIndex : 0u;
    const usize Hips = IsValidJointIndex(Cache.Joints.Hips, Skeleton.Joints.size())
        ? static_cast<usize>(Cache.Joints.Hips)
        : RootJoint;
    if (Hips >= Pose.size()) {
        return;
    }
    const core::Vec3 Current = ExtractHipsTranslationFromPose(Skeleton, static_cast<i32>(Hips), Pose);
    const core::Vec3 Bind = BindModelPosition(Skeleton, Hips);
    const core::Vec3 ToBind{Bind.x - Current.x, 0.0f, Bind.z - Current.z};
    Pose[Hips].Translation += ModelDeltaToJointLocalDelta(Skeleton, Hips, Pose, ToBind);

    const f32 YawRad = ExtractHipsYawFromPose(Skeleton, Cache.Joints.Hips, HipsTPoseRotation(Cache), Pose);
    const f32 TurnedRad = core::WrapSignedRad(YawRad - ClipStartYawRad.value_or(YawRad));
    if (std::abs(TurnedRad) <= 1e-4f) {
        return;
    }
    core::Quat ParentRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 ParentScale{1.0f, 1.0f, 1.0f};
    EvaluateJointParentChain(Skeleton, Hips, Pose, ParentRotation, ParentScale);
    const core::Quat ModelRotation = glm::normalize(ParentRotation * Pose[Hips].Rotation);
    const core::Quat HeldRotation = glm::normalize(glm::angleAxis(-TurnedRad, core::Axis::Up) * ModelRotation);
    Pose[Hips].Rotation = glm::normalize(glm::inverse(ParentRotation) * HeldRotation);
}

}  // namespace

void ExtractRootMotion(EvaluationWorkItem& Item, const RootMotionSpan& Span, f32 PlaybackDeltaSec) {
    const f32 DurationSec = std::max(0.0f, Span.Clip.Clip->DurationSec);
    const f32 ClipStartYawRad = FindClipStartYaw(Item, Span.Clip);
    const bool HasLength = DurationSec > 1e-4f;
    const RootDelta Delta =
        HasLength && PlaybackDeltaSec > 0.0f ? MeasureRootDelta(Item, Span, DurationSec, ClipStartYawRad) : RootDelta{};
    auto& Pending = Item.Run->PendingRootMotion;
    Pending.Active = true;
    Pending.LocalTranslationDelta += core::Vec3{Delta.TranslationM.x, 0.0f, Delta.TranslationM.z};
    Pending.YawDeltaRad += Delta.YawRad;
    HoldHipsOverRoot(Item, HasLength ? std::optional<f32>(ClipStartYawRad) : std::nullopt);
}

void ApplyUpperBodyLayer(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    AnimatorRuntimeComponent& Run = *Item.Run;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const core::StringId Action = Run.TargetUpperBodyAction;
    const f32 Weight = Run.TargetUpperBodyWeight;

    if (Action.IsEmpty() || Weight <= 1e-3f) {
        Run.ActiveUpperBodyAction = {};
        Run.UpperBodyTimeSec = 0.0f;
    } else if (Item.UpperLayerClip.Clip) {
        const f32 LayerDuration = std::max(0.0f, Item.UpperLayerClip.Clip->DurationSec);
        if (Action != Run.ActiveUpperBodyAction) {
            if (!Item.UpperLayerSettings->Looping) {
                Run.UpperBodyTimeSec = 0.0f;
            }
            Run.ActiveUpperBodyAction = Action;
        }
        const f32 PreviousLayerTimeSec = Run.UpperBodyTimeSec;
        Run.UpperBodyTimeSec += PlaybackDeltaSec;
        if (Item.UpperLayerSettings->Looping) {
            Run.UpperBodyTimeSec = KeepLoopTimePrecise(Run.UpperBodyTimeSec, LayerDuration);
        }
        BuildUpperBodyBoneMask(
            Skeleton,
            Cache.Avatar.get(),
            Item.UpperLayerSettings->SpineFeatherWeight,
            Item.UpperLayerSettings->ChestFeatherWeight,
            Scratch.BoneMask
        );
        SampleResolvedClip(
            Skeleton,
            Item.UpperLayerClip,
            Run.UpperBodyTimeSec,
            Item.UpperLayerSettings->Looping,
            Scratch.PoseC,
            Scratch,
            nullptr
        );
        std::span<const JointLocalTransform> AdditiveRef{};
        if (Item.UpperLayerSettings->Additive) {
            SampleResolvedClip(Skeleton, Item.UpperLayerClip, 0.0f, false, Scratch.PoseD, Scratch, nullptr);
            AdditiveRef = Scratch.PoseD;
        }
        ApplyUpperBodyLayerBlend(
            Skeleton,
            Scratch.PoseC,
            Scratch.BoneMask,
            Weight,
            Item.UpperLayerSettings->Additive,
            Item.MeshRun->LocalPoses,
            AdditiveRef
        );
        if (!Item.UpperLayerSettings->Looping && PlaybackDeltaSec > 0.0f && LayerDuration > 1e-4f &&
            Run.UpperBodyTimeSec >= LayerDuration && PreviousLayerTimeSec < LayerDuration) {
            Cache.LocalNotifies.push_back(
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

constexpr f32 GroundHalfLifeSec = 0.04f;
constexpr f32 MaxSlopeProbeSpeedMps = 3.6f;
constexpr f32 StraightLegRatio = 0.975f;
constexpr f32 HighestPelvisM = 0.25f;
constexpr f32 LowestPelvisM = -(FootPlacementParams{}.MaxPelvisDropM + 0.17f);
constexpr f32 PelvisHalfLifeSec = 0.06f;
constexpr f32 PelvisRiseHalfLifeSec = 0.12f;

// The lowest a clip brings the ankle while the foot rolls over the ball.
f32 LowestAnkleHeightM(const EvaluationWorkItem& Item) noexcept {
    return std::max(0.0f, Item.Cache->Joints.AnkleHeightM * 0.6f);
}

FootLockParams FootLockParamsOf(const CachedHumanoidJoints& Joints) noexcept {
    constexpr f32 ContactMarginM = 0.035f;
    constexpr f32 SwingSoleHeightM = 0.04f;
    const f32 StandingJointHeightM = Joints.LeftToes >= 0 ? Joints.BallHeightM : Joints.AnkleHeightM;
    return FootLockParams{
        .BallContactHeightM = Joints.BallHeightM + ContactMarginM,
        .ContactHeightM = Joints.AnkleHeightM + ContactMarginM,
        .SwingClearanceM = std::max(FootLockParams{}.SwingClearanceM, StandingJointHeightM + SwingSoleHeightM),
    };
}

// The hips sink as deep as suits the mannequin's legs, scaled to the character's.
f32 LegScale(const CachedHumanoidJoints& Joints) noexcept {
    constexpr f32 MannequinLegLengthM = 0.793f;
    return Joints.LegLengthM / MannequinLegLengthM;
}

CrouchPoseParams CrouchPoseParamsOf(const CachedHumanoidJoints& Joints) noexcept {
    CrouchPoseParams Crouch;
    Crouch.HipsDropM *= LegScale(Joints);
    Crouch.HipsBackM *= LegScale(Joints);
    return Crouch;
}

LandingAbsorptionParams LandingAbsorptionParamsOf(const CachedHumanoidJoints& Joints) noexcept {
    LandingAbsorptionParams Landing;
    Landing.MaxDropM *= LegScale(Joints);
    return Landing;
}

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
    const bool Advancing = Animation.Playing && Item.SinceLastEvaluationSec > 0.0f;
    return LocomotionFrameInfo{
        .EntityWorldPosition = Item.PositionOnGround,
        .EntityWorldRotation = Item.EntityWorldRotation,
        .EntityWorldScale = Item.EntityWorldScale,
        .DeltaSec = Advancing ? Item.SinceLastEvaluationSec : 0.0f,
        .Grounded = Item.Run->ActiveState == LocomotionAnimationState::Grounded &&
            Item.Run->TargetState == LocomotionAnimationState::Grounded && !Item.ExternalDrive,
        .Crouching = Item.Input->Crouching,
        .UsesClipContacts = Item.Run->PoseOutput.UsesClipContacts,
        .ClipContacts = Item.Run->PoseOutput.ClipContacts,
        .PoseJumpCount = Item.Run->PoseOutput.PoseJumpCount,
        .PlaysRecordedGait = Item.Run->PoseOutput.PlaysRecordedGait,
    };
}

void ApplyLocomotionLeanStep(EvaluationWorkItem& Item, core::Vec3& OutVelocityMps) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    const LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    core::Vec3 AccelerationMps2{0.0f};
    TrackLocomotionVelocity(Frame, Run.Locomotion, OutVelocityMps, AccelerationMps2);
    ApplyLocomotionLean(
        *Item.Skeleton,
        ToLocomotionJoints(Item.Cache->Joints),
        LocomotionLeanParams{},
        Frame,
        OutVelocityMps,
        AccelerationMps2,
        Run.Locomotion,
        Item.MeshRun->LocalPoses
    );
}

void ApplyStrideWarpingStep(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    core::Vec2 ClipDirection = Run.PoseOutput.ClipDirection;
    if (ClipDirection == core::Vec2{0.0f, 0.0f}) {
        const core::Vec3 Travel = glm::inverse(Item.EntityWorldRotation) * VelocityMps;
        const f32 SpeedMps = std::hypot(Travel.x, Travel.z);
        ClipDirection = SpeedMps > 1e-4f ? core::Vec2{Travel.x, Travel.z} / SpeedMps : core::YawForwardXz(0.0f);
    }
    ApplyStrideWarping(
        *Item.Skeleton,
        ToLocomotionJoints(Item.Cache->Joints),
        StrideWarpingParams{},
        MakeLocomotionFrame(Item),
        VelocityMps,
        ClipDirection * Run.PoseOutput.ClipSpeedMps,
        Run.Locomotion,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices
    );
}

bool HasFootPlacement(const EvaluationWorkItem& Item) {
    return Item.FootRun != nullptr && Item.FootRun->Active && Item.FootRun->Weight > 1e-3f;
}

void ApplyFootLockStep(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    if (HasFootPlacement(Item) && Run.Locomotion.HasFootGround) {
        Frame.FootFloorM = Run.Locomotion.FootGroundM;
    }
    ApplyFootLock(
        *Item.Skeleton,
        ToLocomotionJoints(Item.Cache->Joints),
        FootLockParamsOf(Item.Cache->Joints),
        Frame,
        Run.Locomotion,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices
    );
}

struct FootPlacementLeg {
    i32 Thigh = -1;
    i32 Calf = -1;
    i32 Foot = -1;
    f32 GroundM = 0.0f;
    core::Vec3 NormalModel = core::Axis::Up;
};

std::array<FootPlacementLeg, 2> FootPlacementLegs(const EvaluationWorkItem& Item) {
    const CachedHumanoidJoints& Joints = Item.Cache->Joints;
    const FootPlacementRuntimeComponent& Foot = *Item.FootRun;
    const std::array<f32, 2>& GroundM = Item.Run->Locomotion.FootGroundM;
    return {{
        {.Thigh = Joints.LeftThigh,
         .Calf = Joints.LeftCalf,
         .Foot = Joints.LeftFoot,
         .GroundM = GroundM[0],
         .NormalModel = Foot.LeftFootModelNormal},
        {.Thigh = Joints.RightThigh,
         .Calf = Joints.RightCalf,
         .Foot = Joints.RightFoot,
         .GroundM = GroundM[1],
         .NormalModel = Foot.RightFootModelNormal},
    }};
}

void TrackFootGround(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    LocomotionAdjustmentState& State = Item.Run->Locomotion;
    if (!HasFootPlacement(Item)) {
        State.HasFootGround = false;
        return;
    }
    const std::array<f32, 2> ProbedM{
        Item.FootRun->LeftFootGroundModelM.y,
        Item.FootRun->RightFootGroundModelM.y,
    };
    const f32 DeltaSec = MakeLocomotionFrame(Item).DeltaSec;
    const f32 RiseM = VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y));
    for (usize Foot = 0; Foot < ProbedM.size(); ++Foot) {
        if (!State.HasFootGround) {
            State.FootGroundM[Foot] = ProbedM[Foot];
            State.FootGroundVelocityMps[Foot] = 0.0f;
        } else if (DeltaSec > 0.0f) {
            core::Vec3 Offset{0.0f, State.FootGroundM[Foot] - RiseM - ProbedM[Foot], 0.0f};
            const f32 ProbeStepM = ProbedM[Foot] + RiseM - State.FootProbeM[Foot];
            if (std::abs(ProbeStepM) <= MaxSlopeProbeSpeedMps * DeltaSec) {
                Offset.y += ProbeStepM;
            }
            core::Vec3 Velocity{0.0f, State.FootGroundVelocityMps[Foot], 0.0f};
            DecaySpring(Offset, Velocity, GroundHalfLifeSec, DeltaSec);
            State.FootGroundM[Foot] = ProbedM[Foot] + Offset.y;
            State.FootGroundVelocityMps[Foot] = Velocity.y;
        }
        State.FootProbeM[Foot] = ProbedM[Foot];
    }
    State.HasFootGround = true;
}

f32 PelvisReachOffsetM(const EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    const std::vector<core::Mat4>& Model = Item.MeshRun->ModelSpaceMatrices;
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
        const f32 ReachM = std::max(LengthM * StraightLegRatio, glm::distance(Thigh, Foot));
        const f32 PlanarM = std::hypot(Foot.x - Thigh.x, Foot.z - Thigh.z);
        const f32 AnkleM = Leg.GroundM + std::max(LowestAnkleHeightM(Item), Foot.y);
        const f32 HighestThighM = AnkleM + std::sqrt(std::max(0.0f, ReachM * ReachM - PlanarM * PlanarM));
        const f32 BehindM = ((Thigh.x - Foot.x) * Travel.x + (Thigh.z - Foot.z) * Travel.z) / std::max(SpeedMps, 1e-3f);
        const f32 PushesOff = glm::smoothstep(0.0f, 0.25f, BehindM) * glm::smoothstep(0.2f, 1.0f, SpeedMps);
        OffsetM = std::min(OffsetM, (HighestThighM - Thigh.y) * (1.0f - PushesOff));
    }
    return OffsetM;
}

f32 PelvisGroundOffsetM(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    const FootPlacementRuntimeComponent* FootRun = Item.FootRun;
    AnimatorRuntimeComponent& Run = *Item.Run;
    if (FootRun == nullptr) {
        Run.Locomotion.PelvisOffsetM = 0.0f;
        Run.Locomotion.PelvisOffsetVelocityMps = 0.0f;
        Run.Locomotion.PelvisReachM = 0.0f;
        return 0.0f;
    }
    f32 OffsetM = std::clamp(FootRun->PelvisHeightOffsetM, LowestPelvisM, HighestPelvisM);
    if (!HasFootPlacement(Item)) {
        Run.Locomotion.PelvisOffsetM = OffsetM;
        Run.Locomotion.PelvisOffsetVelocityMps = 0.0f;
        Run.Locomotion.PelvisReachM = OffsetM;
        return OffsetM;
    }
    if (OffsetM < -1e-4f) {
        ComputeModelMatrices(*Item.Skeleton, Item.MeshRun->LocalPoses, Item.MeshRun->ModelSpaceMatrices);
        OffsetM = std::max(OffsetM, PelvisReachOffsetM(Item, VelocityMps));
    }
    const LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    const f32 DeltaSec = Frame.DeltaSec;
    if (DeltaSec > 0.0f) {
        const f32 Held = std::exp2(-DeltaSec / PelvisRiseHalfLifeSec);
        OffsetM = std::min(OffsetM, std::lerp(OffsetM, Run.Locomotion.PelvisReachM, Held));
        Run.Locomotion.PelvisReachM = OffsetM;
        const bool OnSteps = Frame.Grounded && !Run.Locomotion.Airborne;
        const f32 RiseM =
            OnSteps ? VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y)) : 0.0f;
        core::Vec3 Shown{0.0f, Run.Locomotion.PelvisOffsetM - RiseM, 0.0f};
        core::Vec3 Velocity{0.0f, Run.Locomotion.PelvisOffsetVelocityMps, 0.0f};
        DampSpring(Shown, Velocity, core::Vec3{0.0f, OffsetM, 0.0f}, PelvisHalfLifeSec, DeltaSec);
        Run.Locomotion.PelvisOffsetM = std::clamp(Shown.y, LowestPelvisM, HighestPelvisM);
        Run.Locomotion.PelvisOffsetVelocityMps = Velocity.y;
    }
    return Run.Locomotion.PelvisOffsetM;
}

void PlaceFoot(EvaluationWorkItem& Item, const FootPlacementLeg& Leg, f32 PelvisOffsetM) {
    SkinnedMeshRuntimeComponent& Shown = *Item.MeshRun;
    if (Leg.Thigh < 0 || Leg.Calf < 0 || !IsValidJointIndex(Leg.Foot, Shown.ModelSpaceMatrices.size())) {
        return;
    }
    const core::Vec4& Animated = Shown.ModelSpaceMatrices[static_cast<usize>(Leg.Foot)][3];
    const f32 AnkleHeightM = std::max(LowestAnkleHeightM(Item), Animated.y - PelvisOffsetM);
    SolveTwoBoneIk(
        *Item.Skeleton,
        Shown.LocalPoses,
        Shown.ModelSpaceMatrices,
        TwoBoneIkTarget{
            .Enabled = true,
            .RootJointIndex = Leg.Thigh,
            .MidJointIndex = Leg.Calf,
            .EndJointIndex = Leg.Foot,
            .TargetModelPosition = {Animated.x, Leg.GroundM + AnkleHeightM, Animated.z},
            .KeepsPosedBend = true,
            .Weight = Item.FootRun->Weight,
            .EndModelNormal = Leg.NormalModel,
        }
    );
}

}  // namespace

void ApplyLocomotionAdjustments(EvaluationWorkItem& Item) {
    AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    AnimatorRuntimeComponent& Run = *Item.Run;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    if (!Item.CorrectsPose) {
        ResetLocomotionAdjustment(Run.Locomotion);
        ComputeModelMatrices(Skeleton, Item.MeshRun->LocalPoses, Item.MeshRun->ModelSpaceMatrices);
        return;
    }

    core::Vec3 VelocityMps{0.0f};
    ApplyLocomotionLeanStep(Item, VelocityMps);
    TrackFootGround(Item, VelocityMps);

    const f32 PelvisOffsetM = PelvisGroundOffsetM(Item, VelocityMps);
    if (std::abs(PelvisOffsetM) > 1e-4f && IsValidJointIndex(Cache.Joints.Hips, Item.MeshRun->LocalPoses.size())) {
        const auto HipsU = static_cast<usize>(Cache.Joints.Hips);
        Item.MeshRun->LocalPoses[HipsU].Translation += ModelDeltaToJointLocalDelta(
            Skeleton,
            HipsU,
            Item.MeshRun->LocalPoses,
            core::Vec3{0.0f, PelvisOffsetM, 0.0f}
        );
    }

    ComputeModelMatrices(Skeleton, Item.MeshRun->LocalPoses, Item.MeshRun->ModelSpaceMatrices);
    ApplyCrouchPose(
        Skeleton,
        ToLocomotionJoints(Cache.Joints),
        CrouchPoseParamsOf(Cache.Joints),
        MakeLocomotionFrame(Item),
        Run.Locomotion,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices
    );
    ApplyLandingAbsorption(
        Skeleton,
        ToLocomotionJoints(Cache.Joints),
        LandingAbsorptionParamsOf(Cache.Joints),
        MakeLocomotionFrame(Item),
        VelocityMps,
        Run.Locomotion,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices
    );
    if (const LocomotionFrameInfo Frame = MakeLocomotionFrame(Item); Frame.DeltaSec > 0.0f) {
        Run.Locomotion.Airborne = !Frame.Grounded;
    }
    ApplyStrideWarpingStep(Item, VelocityMps);

    if (HasFootPlacement(Item)) {
        for (const FootPlacementLeg& Leg : FootPlacementLegs(Item)) {
            PlaceFoot(Item, Leg, PelvisOffsetM);
        }
    }
    ApplyFootLockStep(Item);
}

namespace {

core::Vec3 ToModelSpace(const EvaluationWorkItem& Item, const core::WorldPosition64& WorldPosition) {
    const auto InverseOf = [](f32 Scale) {
        return std::abs(Scale) > 1e-4f ? 1.0f / Scale : 1.0f;
    };
    const core::Vec3& Scale = Item.EntityWorldScale;
    const core::Vec3 FromEntity{WorldPosition.OffsetFrom(Item.EntityWorldPosition)};
    return (glm::inverse(Item.EntityWorldRotation) * FromEntity) *
        core::Vec3{InverseOf(Scale.x), InverseOf(Scale.y), InverseOf(Scale.z)};
}

void LookAtTarget(EvaluationWorkItem& Item, const LookAtIkComponent& LookAt) {
    const auto& Joints = Item.Cache->Joints;
    SolveLookAtIk(
        *Item.Skeleton,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices,
        LookAtIkTarget{
            .Enabled = true,
            .UpperChestJointIndex = Joints.UpperChest,
            .NeckJointIndex = Joints.Neck,
            .HeadJointIndex = Joints.Head,
            .LeftEyeJointIndex = Joints.LeftEye,
            .RightEyeJointIndex = Joints.RightEye,
            .TargetModelPosition = ToModelSpace(Item, LookAt.TargetWorldPosition),
            .Weight = LookAt.Weight,
            .MaxYawRad = core::ToRadians(LookAt.MaxYawDeg).Value,
            .MaxPitchRad = core::ToRadians(LookAt.MaxPitchDeg).Value,
            .HasHeadTPoseModelRotation = Joints.HasHeadTPose,
            .HeadTPoseModelRotation = Joints.HeadTPoseModelRotation,
        }
    );
}

struct ArmJoints {
    i32 Upper = -1;
    i32 Lower = -1;
    i32 Hand = -1;
};

void ReachWithArm(
    EvaluationWorkItem& Item,
    const ArmJoints& Arm,
    const core::Vec3& TargetModelM,
    const core::Vec3& ElbowDirection,
    const core::Vec3& DefaultElbowDirection
) {
    if (Arm.Upper < 0 || Arm.Lower < 0 || Arm.Hand < 0) {
        return;
    }
    const f32 Length = glm::length(ElbowDirection);
    SolveTwoBoneIk(
        *Item.Skeleton,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices,
        TwoBoneIkTarget{
            .Enabled = true,
            .RootJointIndex = Arm.Upper,
            .MidJointIndex = Arm.Lower,
            .EndJointIndex = Arm.Hand,
            .TargetModelPosition = TargetModelM,
            .PoleVectorModelDirection =
                Length > 1e-4f ? ElbowDirection / Length : glm::normalize(DefaultElbowDirection),
            .Weight = Item.HandComponent->Weight,
        }
    );
}

}  // namespace

void ApplyLookAtAndHandIk(EvaluationWorkItem& Item) {
    const auto& Joints = Item.Cache->Joints;
    if (Item.LookAtComponent != nullptr && Item.LookAtComponent->Weight > 1e-3f && Joints.Head >= 0) {
        LookAtTarget(Item, *Item.LookAtComponent);
    }
    if (Item.HandComponent == nullptr || Item.HandComponent->Weight <= 1e-3f) {
        return;
    }
    const HandIkComponent& Hands = *Item.HandComponent;
    const HandIkComponent Defaults{};
    ReachWithArm(
        Item,
        {.Upper = Joints.LeftUpperArm, .Lower = Joints.LeftLowerArm, .Hand = Joints.LeftHand},
        Hands.LeftTargetModelM,
        Hands.LeftPoleModelDirection,
        Defaults.LeftPoleModelDirection
    );
    ReachWithArm(
        Item,
        {.Upper = Joints.RightUpperArm, .Lower = Joints.RightLowerArm, .Hand = Joints.RightHand},
        Hands.RightTargetModelM,
        Hands.RightPoleModelDirection,
        Defaults.RightPoleModelDirection
    );
}

}  // namespace plana::anim
