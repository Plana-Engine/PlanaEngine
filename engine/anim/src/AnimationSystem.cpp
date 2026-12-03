#include "plana/anim/AnimationSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <utility>

#include "plana/anim/MmdRigSolver.h"
#include "plana/core/Profiler.h"
#include "plana/core/Timer.h"

namespace plana::anim {

namespace {

[[nodiscard]] core::Quat ReadQuatAt(std::span<const f32> Values, u32 BaseFloatIdx) noexcept {
    const core::Quat Raw{
        Values[BaseFloatIdx + 3u],
        Values[BaseFloatIdx + 0u],
        Values[BaseFloatIdx + 1u],
        Values[BaseFloatIdx + 2u],
    };
    if (!std::isfinite(Raw.w) || !std::isfinite(Raw.x) || !std::isfinite(Raw.y) || !std::isfinite(Raw.z)) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const f32 LenSq = glm::dot(Raw, Raw);
    return (LenSq > 1e-8f) ? (Raw / std::sqrt(LenSq)) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
}

[[nodiscard]] core::Vec3 ReadVec3At(std::span<const f32> Values, u32 BaseFloatIdx) noexcept {
    const core::Vec3 Raw{
        Values[BaseFloatIdx + 0u],
        Values[BaseFloatIdx + 1u],
        Values[BaseFloatIdx + 2u],
    };
    if (!std::isfinite(Raw.x) || !std::isfinite(Raw.y) || !std::isfinite(Raw.z)) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    return Raw;
}

[[nodiscard]] core::Quat SlerpShortest(const core::Quat& Qa, const core::Quat& Qb, f32 Alpha) noexcept {
    const f32 T = std::clamp(Alpha, 0.0f, 1.0f);
    const core::Quat AdjustedB = (glm::dot(Qa, Qb) < 0.0f) ? -Qb : Qb;
    return glm::normalize(glm::slerp(Qa, AdjustedB, T));
}

[[nodiscard]] core::Quat ExtractRotFromMatrix(const core::Mat4& Mat) noexcept {
    const core::Vec3 C0{Mat[0]};
    const core::Vec3 C1{Mat[1]};
    const core::Vec3 C2{Mat[2]};
    const f32 L0 = glm::length(C0);
    const f32 L1 = glm::length(C1);
    const f32 L2 = glm::length(C2);
    if (L0 <= 1e-6f || L1 <= 1e-6f || L2 <= 1e-6f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Mat3 Rot{C0 / L0, C1 / L1, C2 / L2};
    if (glm::determinant(Rot) < 0.0f) {
        Rot[0] = -Rot[0];
    }
    return glm::normalize(glm::quat_cast(Rot));
}

void InitializeBindPose(const asset::SkeletonAssetData& Skeleton, std::vector<JointLocalTransform>& OutLocalPoses) {
    OutLocalPoses.resize(Skeleton.Joints.size());
    for (usize JIdx = 0; JIdx < Skeleton.Joints.size(); ++JIdx) {
        const asset::SkeletonJointDesc& Joint = Skeleton.Joints[JIdx];
        OutLocalPoses[JIdx] = JointLocalTransform{
            .Translation = Joint.BindTranslation,
            .Rotation = Joint.BindRotation,
            .Scale = Joint.BindScale,
        };
    }
}

struct ResolvedClipRef {
    asset::AnimationAssetPtr Clip;
    asset::SkeletonAssetPtr SourceSkeleton;
    RetargetRigPairPtr RigPair;
};

struct ClipLeaseSlot {
    std::string Path;
    asset::AnimationLease Lease;
    std::string CachedSourceAvatarPath;
    asset::HumanoidAvatarPtr CachedSourceAvatar;
    std::string SourceSkeletonPath;
    asset::SkeletonLease SourceSkeletonLease;
    core::Uuid CachedSourceSkeletonHash{};
    core::Uuid CachedTargetSkeletonHash{};
    const asset::HumanoidAvatarData* CachedTargetAvatarPtr = nullptr;
    RetargetRigPairPtr CachedRigPair;
};

struct RetargetPairKey {
    core::Uuid SourceSkeletonHash{};
    core::Uuid TargetSkeletonHash{};

    constexpr bool operator==(const RetargetPairKey&) const noexcept = default;
};

struct RetargetPairKeyHasher {
    [[nodiscard]] constexpr usize operator()(const RetargetPairKey& Key) const noexcept {
        const core::UuidHasher Hasher{};
        const usize H1 = Hasher(Key.SourceSkeletonHash);
        const usize H2 = Hasher(Key.TargetSkeletonHash);
        return H1 ^ (H2 + 0x9E3779B97F4A7C15ULL + (H1 << 6u) + (H1 >> 2u));
    }
};

bool DidPhaseCrossThreshold(f32 PrevPhase, f32 CurrPhase, f32 TriggerPhase) noexcept {
    if (std::abs(CurrPhase - PrevPhase) <= 1e-6f) {
        return false;
    }
    if (CurrPhase > PrevPhase) {
        return PrevPhase < TriggerPhase && TriggerPhase <= CurrPhase;
    }
    // Wrapped across 1.0 -> 0.0
    return TriggerPhase > PrevPhase || TriggerPhase <= CurrPhase;
}

void AccumulateMorphWeight(
    std::vector<ActiveMorphWeightEntry>& List,
    std::string_view MeshPath,
    std::string_view MorphName,
    i32 MorphIdx,
    f32 Weight
) {
    if (!std::isfinite(Weight) || std::abs(Weight) <= 1e-4f) {
        return;
    }
    for (ActiveMorphWeightEntry& Existing : List) {
        const bool SameMesh = Existing.MeshLogicalPath == MeshPath;
        const bool SameTarget = (MorphIdx >= 0 && Existing.MorphTargetIndex == MorphIdx) ||
            (!MorphName.empty() && Existing.MorphTargetName == MorphName);
        if (SameMesh && SameTarget) {
            Existing.Weight = std::clamp(Existing.Weight + Weight, 0.0f, 1.5f);
            return;
        }
    }
    List.push_back(
        ActiveMorphWeightEntry{
            .MeshLogicalPath = std::string(MeshPath),
            .MorphTargetName = std::string(MorphName),
            .MorphTargetIndex = MorphIdx,
            .Weight = std::clamp(Weight, 0.0f, 1.5f),
        }
    );
}

}  // namespace

void SampleAnimationClip(
    const asset::SkeletonAssetData& Skeleton,
    const asset::AnimationAssetData& Clip,
    f32 TimeSeconds,
    bool Looping,
    std::vector<JointLocalTransform>& OutLocalPoses
) {
    InitializeBindPose(Skeleton, OutLocalPoses);
    if (Skeleton.Joints.empty() || Clip.Channels.empty()) {
        return;
    }

    const f32 SafeTime = std::isfinite(TimeSeconds) ? TimeSeconds : 0.0f;
    f32 EvalTime = 0.0f;
    if (std::isfinite(Clip.DurationSeconds) && Clip.DurationSeconds > 1e-5f) {
        if (Looping) {
            EvalTime = std::fmod(SafeTime, Clip.DurationSeconds);
            if (EvalTime < 0.0f) {
                EvalTime += Clip.DurationSeconds;
            }
        } else {
            EvalTime = std::clamp(SafeTime, 0.0f, Clip.DurationSeconds);
        }
    }
    if (!std::isfinite(EvalTime)) {
        EvalTime = 0.0f;
    }

    for (const asset::AnimationChannelBinaryDesc& Ch : Clip.Channels) {
        if (!asset::IsJointPoseProperty(Ch.TargetProperty) || Ch.SampleCount == 0 ||
            Ch.TargetJointIndex >= OutLocalPoses.size()) {
            continue;
        }
        const u32 Stride = (Ch.TargetProperty == asset::AnimationTargetProperty::Rotation) ? 4u : 3u;
        if (static_cast<u64>(Ch.FirstTimeIndex) + Ch.SampleCount > Clip.KeyframeTimes.size() ||
            static_cast<u64>(Ch.FirstValueIndex) + static_cast<u64>(Ch.SampleCount) * Stride >
                Clip.KeyframeValues.size()) {
            continue;
        }

        const std::span<const f32> Times(Clip.KeyframeTimes.data() + Ch.FirstTimeIndex, Ch.SampleCount);

        u32 Frame0 = 0;
        u32 Frame1 = 0;
        f32 Alpha = 0.0f;

        if (Ch.SampleCount == 1 || EvalTime <= Times.front()) {
            Frame0 = 0;
            Frame1 = 0;
        } else if (EvalTime >= Times.back()) {
            Frame0 = Ch.SampleCount - 1u;
            Frame1 = Frame0;
        } else {
            const auto UpperIt = std::ranges::upper_bound(Times, EvalTime);
            const auto RawDist = static_cast<u32>(std::distance(Times.begin(), UpperIt));
            Frame1 = std::clamp(RawDist, 1u, Ch.SampleCount - 1u);
            Frame0 = Frame1 - 1u;
            const f32 Span = Times[Frame1] - Times[Frame0];
            if (Ch.Interpolation != asset::AnimationInterpolation::Step && std::isfinite(Span) && Span > 1e-6f) {
                Alpha = std::clamp((EvalTime - Times[Frame0]) / Span, 0.0f, 1.0f);
            }
        }

        JointLocalTransform& TargetJoint = OutLocalPoses[Ch.TargetJointIndex];
        const u32 ValBase0 = Ch.FirstValueIndex + Frame0 * Stride;
        const u32 ValBase1 = Ch.FirstValueIndex + Frame1 * Stride;

        switch (Ch.TargetProperty) {
            case asset::AnimationTargetProperty::Translation: {
                const core::Vec3 V0 = ReadVec3At(Clip.KeyframeValues, ValBase0);
                const core::Vec3 V1 = ReadVec3At(Clip.KeyframeValues, ValBase1);
                TargetJoint.Translation = glm::mix(V0, V1, Alpha);
                break;
            }
            case asset::AnimationTargetProperty::Rotation: {
                const core::Quat Q0 = ReadQuatAt(Clip.KeyframeValues, ValBase0);
                const core::Quat Q1 = ReadQuatAt(Clip.KeyframeValues, ValBase1);
                TargetJoint.Rotation = SlerpShortest(Q0, Q1, Alpha);
                break;
            }
            case asset::AnimationTargetProperty::Scale: {
                const core::Vec3 S0 = ReadVec3At(Clip.KeyframeValues, ValBase0);
                const core::Vec3 S1 = ReadVec3At(Clip.KeyframeValues, ValBase1);
                TargetJoint.Scale = glm::mix(S0, S1, Alpha);
                break;
            }
            default:
                break;
        }
    }
}

void BlendLocalPoses(
    std::span<const JointLocalTransform> PoseA,
    std::span<const JointLocalTransform> PoseB,
    f32 Alpha,
    std::vector<JointLocalTransform>& OutBlended
) {
    const usize Count = std::min(PoseA.size(), PoseB.size());
    OutBlended.resize(Count);
    const f32 T = std::clamp(Alpha, 0.0f, 1.0f);
    for (usize Idx = 0; Idx < Count; ++Idx) {
        OutBlended[Idx].Translation = glm::mix(PoseA[Idx].Translation, PoseB[Idx].Translation, T);
        OutBlended[Idx].Rotation = SlerpShortest(PoseA[Idx].Rotation, PoseB[Idx].Rotation, T);
        OutBlended[Idx].Scale = glm::mix(PoseA[Idx].Scale, PoseB[Idx].Scale, T);
    }
}

struct CachedHumanoidJoints {
    bool Resolved = false;
    bool HasHipsTPose = false;
    bool HasHeadTPose = false;
    core::Quat HipsTPoseModelRot{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat HeadTPoseModelRot{1.0f, 0.0f, 0.0f, 0.0f};
    i32 Hips = -1;
    i32 UpperChest = -1;
    i32 Neck = -1;
    i32 Head = -1;
    i32 LeftEye = -1;
    i32 RightEye = -1;
    i32 LeftThigh = -1;
    i32 LeftCalf = -1;
    i32 LeftFoot = -1;
    i32 RightThigh = -1;
    i32 RightCalf = -1;
    i32 RightFoot = -1;
    i32 LeftUpperArm = -1;
    i32 LeftLowerArm = -1;
    i32 LeftHand = -1;
    i32 RightUpperArm = -1;
    i32 RightLowerArm = -1;
    i32 RightHand = -1;
};

// Per-entity rebuildable caches of AnimationSystem (asset leases, joint indices, skinning matrices, SpringBone rig,
// last-evaluation telemetry). Everything the next evaluation reads back lives in the entity's AnimRuntimeComponent,
// so dropping this table (ResetState) never changes the animation result.
struct EntityAnimRuntimeState {
    // This tick's evaluation copy of the Animator while an external clock drives it (AnimatorComponent
    // ExternalDrive*): rebuilt from the component every tick, so evaluation never writes the authored fields.
    AnimatorComponent DrivenAnimator;

    // Skinning matrices of the last evaluation for the renderer (model-space matrices and local poses are carried
    // state in AnimRuntimeComponent).
    std::vector<core::Mat4> SkinningMatrices;
    std::string LastActiveClipPath;

    // Cached clip-start (t = 0) Hips yaw for the active Root Motion clip, so the per-tick yaw lock and
    // translation re-basing never re-sample the clip start pose. Keyed by weak ownership (immune to a
    // reloaded asset reusing a freed address) and invalidated whenever the Hips joint / T-pose is re-resolved.
    std::weak_ptr<const asset::AnimationAssetData> RootYawBaseClip;
    std::weak_ptr<const RetargetRigPair> RootYawBaseRigPair;
    bool RootYawBaseValid = false;
    f32 RootYawBaseRad = 0.0f;

    CachedHumanoidJoints Joints{};
    std::string CachedSkeletonPath;
    std::string CachedAvatarPath;
    asset::SkeletonLease SkeletonLease;
    asset::HumanoidAvatarPtr Avatar;

    world::EntityId MasterPoseEntity{};
    std::array<ClipLeaseSlot, 6> FixedClipLeases{};
    std::unordered_map<std::string, ClipLeaseSlot> GraphClipLeases;

    std::vector<f32> LastBlendWeights2D;
    std::vector<std::string> LastBlendClips2D;

    std::vector<ActiveMorphWeightEntry> ActiveMorphWeights;
    std::vector<ActiveMorphWeightEntry> PrevMorphWeights;
    std::vector<AnimNotifyEvent> LocalNotifies;

    // SpringBone rig (rebuilt when avatar / skeleton / budget change); the Verlet state is in AnimRuntimeComponent.
    SpringBoneRig SpringRig;
    asset::HumanoidAvatarPtr SpringRigAvatar;
    asset::SkeletonAssetPtr SpringRigSkeleton;
    u32 SpringRigMaxJoints = 0;

    // M8 M3: last MMD rig evaluation (append bones + IK) of a PMX-converted skeleton.
    MmdSolveStats MmdStats{};
};

namespace {

struct EvalSampleInput {
    ResolvedClipRef Ref;
    core::Vec2 VelocityLocal{0.0f, 0.0f};
    f32 PlaybackScale = 1.0f;
};

struct EvalWorkItem {
    world::EntityId Entity{};
    f32 EffectiveDeltaSeconds = 0.0f;
    SkeletalMeshComponent* SkelMesh = nullptr;
    AnimatorComponent* Animator = nullptr;
    FootPlacementComponent* FootComp = nullptr;
    LookAtIkComponent* LookAtComp = nullptr;
    HandIkComponent* HandComp = nullptr;
    ExpressionComponent* ExprComp = nullptr;
    // An external clock drives the clip this tick: auto blink pauses (the clip's morph keys own the face).
    bool ExternalDrive = false;
    core::WorldPos64 EntityWorldPos{0.0, 0.0, 0.0};
    core::Quat EntityWorldRot{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityWorldScale{1.0f, 1.0f, 1.0f};

    EntityAnimRuntimeState* State = nullptr;
    // Valid only during Step(): no structural change touches the AnimRuntime pool while workers run.
    AnimRuntimeComponent* Carried = nullptr;
    asset::SkeletonAssetPtr Skeleton;
    const AnimGraphProfile* GraphProfile = nullptr;

    ResolvedClipRef SingleClip{};
    ResolvedClipRef IdleClip{};
    ResolvedClipRef WalkClip{};
    ResolvedClipRef RunClip{};
    ResolvedClipRef JumpClip{};
    ResolvedClipRef OverrideClip{};

    std::vector<EvalSampleInput> GraphSamples2D;
    ResolvedClipRef ActiveStateClip{};
    bool ActiveStateLooping = false;
    bool ActiveStateExtractsRootMotion = false;
    std::string ActiveStateOnFinish;

    ResolvedClipRef UpperLayerClip{};
    bool UpperLayerAdditive = false;
    bool UpperLayerLooping = true;
    f32 UpperSpineFeather = 0.45f;
    f32 UpperChestFeather = 0.85f;

    // SpringBone secondary physics (nullptr SpringComp = not simulated this evaluation).
    const SpringBoneComponent* SpringComp = nullptr;
    const SpringBoneTuningParams* SpringTuning = nullptr;
    f32 TickDeltaSeconds = 0.0f;
    f64 SpringSimTimeSeconds = 0.0;
};

thread_local AnimWorkerScratch WorkerScratch;
thread_local MmdSolveScratch MmdWorkerScratch;
// Per-chain IK on / off of the evaluated clip (empty = every chain on).
thread_local std::vector<u8> MmdIkEnabledScratch;

void SampleResolvedClip(
    const asset::SkeletonAssetData& TargetSkeleton,
    const ResolvedClipRef& Ref,
    f32 TimeSeconds,
    bool Looping,
    std::vector<JointLocalTransform>& OutPose,
    AnimWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphs = nullptr
) {
    if (!Ref.Clip) {
        InitializeBindPose(TargetSkeleton, OutPose);
        if (OptionalOutMorphs != nullptr) {
            OptionalOutMorphs->clear();
        }
        return;
    }
    SampleClipRetargeted(
        TargetSkeleton,
        *Ref.Clip,
        Ref.SourceSkeleton.get(),
        Ref.RigPair.get(),
        TimeSeconds,
        Looping,
        OutPose,
        Scratch,
        OptionalOutMorphs
    );
}

core::Vec3 ExtractHipsTranslationFromPose(
    const asset::SkeletonAssetData& Skel,
    i32 HipsJointIdx,
    std::span<const JointLocalTransform> Pose
) {
    const usize Count = std::min(Skel.Joints.size(), Pose.size());
    if (Count == 0u) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const usize TargetIdx = (HipsJointIdx >= 0 && std::cmp_less(HipsJointIdx, Count))
        ? static_cast<usize>(HipsJointIdx)
        : (Skel.RootJointIndex < Count ? Skel.RootJointIndex : 0u);
    core::Vec3 Pos = Pose[TargetIdx].Translation;
    i32 ParentIdx = Skel.Joints[TargetIdx].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIdx >= 0 && std::cmp_less(ParentIdx, Count) && GuardHops < Count) {
        const JointLocalTransform& Parent = Pose[static_cast<usize>(ParentIdx)];
        Pos = Parent.Translation + (Parent.Rotation * (Parent.Scale * Pos));
        ParentIdx = Skel.Joints[static_cast<usize>(ParentIdx)].ParentIndex;
        ++GuardHops;
    }
    return Pos;
}

void EvaluateJointParentChain(
    const asset::SkeletonAssetData& Skel,
    usize TargetIdx,
    std::span<const JointLocalTransform> Pose,
    core::Quat& OutParentModelRot,
    core::Vec3& OutParentModelScale
) noexcept {
    OutParentModelRot = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    OutParentModelScale = core::Vec3{1.0f, 1.0f, 1.0f};
    const usize Count = std::min(Skel.Joints.size(), Pose.size());
    if (TargetIdx >= Count) {
        return;
    }
    i32 ParentIdx = Skel.Joints[TargetIdx].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIdx >= 0 && std::cmp_less(ParentIdx, Count) && GuardHops < Count) {
        const JointLocalTransform& Parent = Pose[static_cast<usize>(ParentIdx)];
        OutParentModelRot = glm::normalize(Parent.Rotation * OutParentModelRot);
        OutParentModelScale = Parent.Scale * OutParentModelScale;
        ParentIdx = Skel.Joints[static_cast<usize>(ParentIdx)].ParentIndex;
        ++GuardHops;
    }
}

core::Vec3 ModelDeltaToJointLocalDelta(
    const asset::SkeletonAssetData& Skel,
    usize TargetIdx,
    std::span<const JointLocalTransform> Pose,
    const core::Vec3& ModelDelta
) noexcept {
    core::Quat ParentRot{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 ParentScale{1.0f, 1.0f, 1.0f};
    EvaluateJointParentChain(Skel, TargetIdx, Pose, ParentRot, ParentScale);
    const core::Vec3 InvScale{
        (std::abs(ParentScale.x) > 1e-5f) ? (1.0f / ParentScale.x) : 1.0f,
        (std::abs(ParentScale.y) > 1e-5f) ? (1.0f / ParentScale.y) : 1.0f,
        (std::abs(ParentScale.z) > 1e-5f) ? (1.0f / ParentScale.z) : 1.0f,
    };
    return (glm::inverse(ParentRot) * ModelDelta) * InvScale;
}

core::Vec3 ExtractHipsBindModelPos(const asset::SkeletonAssetData& Skel, usize TargetIdx) noexcept {
    if (Skel.Joints.empty() || TargetIdx >= Skel.Joints.size()) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    core::Vec3 Pos = Skel.Joints[TargetIdx].BindTranslation;
    i32 ParentIdx = Skel.Joints[TargetIdx].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIdx >= 0 && std::cmp_less(ParentIdx, Skel.Joints.size()) && GuardHops < Skel.Joints.size()) {
        const asset::SkeletonJointDesc& Parent = Skel.Joints[static_cast<usize>(ParentIdx)];
        Pos = Parent.BindTranslation + (Parent.BindRotation * (Parent.BindScale * Pos));
        ParentIdx = Parent.ParentIndex;
        ++GuardHops;
    }
    return Pos;
}

// True when both refer to the same shared object (or are both empty); never compares raw addresses.
template <typename T>
bool SameOwner(const std::weak_ptr<T>& Cached, const std::shared_ptr<T>& Current) noexcept {
    return !Cached.owner_before(Current) && !Current.owner_before(Cached);
}

f32 WrapAnglePi(f32 AngleRad) noexcept {
    while (AngleRad > glm::pi<f32>()) {
        AngleRad -= glm::two_pi<f32>();
    }
    while (AngleRad < -glm::pi<f32>()) {
        AngleRad += glm::two_pi<f32>();
    }
    return AngleRad;
}

// Extracts pitch-invariant horizontal yaw (rad) of Hips in canonical character space using the
// lateral (+X) axis so full 360-degree forward/backward somersaults never trigger 180-deg yaw flips.
f32 ExtractHipsYawFromPose(
    const asset::SkeletonAssetData& Skel,
    i32 HipsJointIdx,
    const core::Quat& HipsTPoseModelRot,
    std::span<const JointLocalTransform> Pose
) noexcept {
    const usize Count = std::min(Skel.Joints.size(), Pose.size());
    if (Count == 0u) {
        return 0.0f;
    }
    const usize TargetIdx = (HipsJointIdx >= 0 && std::cmp_less(HipsJointIdx, Count))
        ? static_cast<usize>(HipsJointIdx)
        : (Skel.RootJointIndex < Count ? Skel.RootJointIndex : 0u);
    core::Quat ParentRot{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 UnusedScale{1.0f, 1.0f, 1.0f};
    EvaluateJointParentChain(Skel, TargetIdx, Pose, ParentRot, UnusedScale);
    const core::Quat HipsModelRot = glm::normalize(ParentRot * Pose[TargetIdx].Rotation);
    const core::Quat CanonRot = glm::normalize(HipsModelRot * glm::inverse(HipsTPoseModelRot));
    const core::Vec3 CanonLeft = CanonRot * core::Vec3{1.0f, 0.0f, 0.0f};
    const f32 HorizSq = CanonLeft.x * CanonLeft.x + CanonLeft.z * CanonLeft.z;
    if (HorizSq <= 1e-6f) {
        return 0.0f;
    }
    return std::atan2(-CanonLeft.z, CanonLeft.x);
}

void EvaluateWorkItemOnWorker(EvalWorkItem& Item) {
    AnimWorkerScratch& Scratch = WorkerScratch;
    EntityAnimRuntimeState& State = *Item.State;
    AnimRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skel = *Item.Skeleton;
    const f32 DeltaSeconds = Item.EffectiveDeltaSeconds;

    State.LocalNotifies.clear();
    State.PrevMorphWeights = State.ActiveMorphWeights;
    State.ActiveMorphWeights.clear();
    Scratch.ClipMorphScratch.clear();

    // Keep physics ragdoll skeletal matrices intact while still evaluating expressions & auto-blink below!
    const bool HoldRagdollPose = Run.RagdollDriven &&
        (Item.Animator == nullptr || Item.Animator->LocomotionState == LocomotionAnimState::Ragdoll);
    if (!HoldRagdollPose) {
        Run.RagdollDriven = false;
    }

    if (HoldRagdollPose) {
        // Ragdoll matrices remain authoritative; proceed directly to morph/expression evaluation.
    } else if (Item.Animator == nullptr) {
        InitializeBindPose(Skel, Run.LocalPoses);
        ComputeModelAndSkinningMatrices(
            Skel,
            Run.LocalPoses,
            Run.ModelSpaceMatrices,
            State.SkinningMatrices,
            Scratch.VisitState
        );
    } else {
        AnimatorComponent& Anim = *Item.Animator;
        if (!std::isfinite(Anim.CurrentTimeSeconds)) {
            Anim.CurrentTimeSeconds = 0.0f;
        }
        if (!std::isfinite(Anim.NormalizedPhase)) {
            Anim.NormalizedPhase = 0.0f;
        }
        if (!std::isfinite(Anim.UpperBodyTimeSeconds)) {
            Anim.UpperBodyTimeSeconds = 0.0f;
        }

        const f32 SafeSpeed = std::isfinite(Anim.PlaybackSpeed) ? Anim.PlaybackSpeed : 1.0f;
        const f32 SafeDt =
            (Anim.Playing && std::isfinite(DeltaSeconds) && DeltaSeconds > 0.0f) ? (DeltaSeconds * SafeSpeed) : 0.0f;
        const f32 PrevGlobalTime = Anim.CurrentTimeSeconds;
        Anim.CurrentTimeSeconds += SafeDt;
        if (std::abs(Anim.CurrentTimeSeconds) > 86400.0f) {
            Anim.CurrentTimeSeconds = std::fmod(Anim.CurrentTimeSeconds, 3600.0f);
        }

        Anim.NormalizedPhase = std::fmod(Anim.NormalizedPhase, 1.0f);
        if (Anim.NormalizedPhase < 0.0f) {
            Anim.NormalizedPhase += 1.0f;
        }
        const f32 PrevNormalizedPhase = Anim.NormalizedPhase;

        // Snapshot current pose whenever LocomotionState changes (prevents 3-way crossfade snaps
        // and seamlessly blends out of settled Ragdoll into GetUpFront/GetUpBack!).
        if (!Run.StateInitialized) {
            Run.ActiveState = Anim.LocomotionState;
            Run.ActiveCustomStateName =
                (Anim.LocomotionState == LocomotionAnimState::CustomState) ? Anim.CustomStateName : std::string{};
            Run.StateTransitionElapsed = 10.0f;
            Run.StateLocalTimeSeconds = 0.0f;
            Run.StateInitialized = true;
            Run.HasPrevRootSample = false;
        } else if (
            Anim.LocomotionState != Run.ActiveState ||
            (Anim.LocomotionState == LocomotionAnimState::CustomState &&
             Anim.CustomStateName != Run.ActiveCustomStateName)
        ) {
            Run.FrozenTransitionPose = Run.LocalPoses;
            Run.ActiveState = Anim.LocomotionState;
            Run.ActiveCustomStateName =
                (Anim.LocomotionState == LocomotionAnimState::CustomState) ? Anim.CustomStateName : std::string{};
            Run.StateTransitionElapsed = 0.0f;
            Run.StateLocalTimeSeconds = 0.0f;
            Run.HasPrevRootSample = false;
        } else if (Anim.Playing && DeltaSeconds > 0.0f) {
            Run.StateTransitionElapsed += DeltaSeconds;
            Run.StateLocalTimeSeconds += SafeDt;
        }

        if (Run.ActiveState == LocomotionAnimState::Ragdoll) {
            if (Run.LocalPoses.size() != Skel.Joints.size()) {
                InitializeBindPose(Skel, Run.LocalPoses);
            }
            ComputeModelAndSkinningMatrices(
                Skel,
                Run.LocalPoses,
                Run.ModelSpaceMatrices,
                State.SkinningMatrices,
                Scratch.VisitState
            );
        } else {
            bool ExtractRootThisTick = Anim.EnableRootMotion;
            ResolvedClipRef RootMotionClipRef{};
            f32 RootPrevEvalTime = PrevGlobalTime;
            f32 RootCurrEvalTime = Anim.CurrentTimeSeconds;
            bool RootLooping = Anim.Looping;
            bool CheckStateOnFinish = false;

            State.LastBlendWeights2D.clear();
            State.LastBlendClips2D.clear();
            State.LastActiveClipPath.clear();

            MmdIkEnabledScratch.clear();
            if (Anim.Mode == AnimPlaybackMode::SingleClip) {
                // VMD IK on / off keys of a clip cooked for this skeleton (not retargeted).
                if (!Skel.MmdRig.IkChains.empty() && Item.SingleClip.Clip && !Item.SingleClip.RigPair) {
                    const asset::AnimationAssetData& Clip = *Item.SingleClip.Clip;
                    f32 IkTime = Anim.CurrentTimeSeconds;
                    if (Anim.Looping && Clip.DurationSeconds > 1e-4f) {
                        IkTime = std::fmod(IkTime, Clip.DurationSeconds);
                        if (IkTime < 0.0f) {
                            IkTime += Clip.DurationSeconds;
                        }
                    }
                    SampleMmdIkEnabled(Skel.MmdRig, Clip, IkTime, MmdIkEnabledScratch);
                }
                SampleResolvedClip(
                    Skel,
                    Item.SingleClip,
                    Anim.CurrentTimeSeconds,
                    Anim.Looping,
                    Run.LocalPoses,
                    Scratch,
                    &Scratch.ClipMorphScratch
                );
                RootMotionClipRef = Item.SingleClip;
                if (Item.SingleClip.Clip) {
                    State.LastActiveClipPath = Item.SingleClip.Clip->LogicalPath;
                }
            } else if (Anim.Mode == AnimPlaybackMode::AnimGraph && Item.GraphProfile != nullptr) {
                if (Run.ActiveState == LocomotionAnimState::Grounded && !Item.GraphSamples2D.empty()) {
                    core::Vec2 QueryVel = Anim.LocalMoveVelocity;
                    if (glm::dot(QueryVel, QueryVel) <= 1e-4f && Anim.LocomotionSpeedMps > 0.02f) {
                        QueryVel = core::Vec2{0.0f, Anim.LocomotionSpeedMps};
                    }

                    EvaluateBlendSpace2DWeights(Item.GraphProfile->LocomotionSamples2D, QueryVel, Scratch.BlendWeights);
                    State.LastBlendWeights2D = Scratch.BlendWeights;
                    State.LastBlendClips2D.reserve(Item.GraphProfile->LocomotionSamples2D.size());
                    for (const BlendSpaceSample2D& SampleDesc : Item.GraphProfile->LocomotionSamples2D) {
                        State.LastBlendClips2D.push_back(SampleDesc.ClipPath);
                    }

                    // Phase-synchronized cycle duration across active 2D blend space clips.
                    f32 WeightedDuration = 0.0f;
                    f32 MovingWeightSum = 0.0f;
                    for (usize SIdx = 0; SIdx < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size());
                         ++SIdx) {
                        const f32 W = Scratch.BlendWeights[SIdx];
                        const EvalSampleInput& SIn = Item.GraphSamples2D[SIdx];
                        if (W > 1e-4f && SIn.Ref.Clip && glm::length(SIn.VelocityLocal) > 0.1f &&
                            SIn.Ref.Clip->DurationSeconds > 0.05f) {
                            WeightedDuration += W * (SIn.Ref.Clip->DurationSeconds / std::max(0.1f, SIn.PlaybackScale));
                            MovingWeightSum += W;
                        }
                    }
                    const f32 EffectiveDur = (MovingWeightSum > 1e-3f) ? (WeightedDuration / MovingWeightSum) : 1.0f;
                    if (EffectiveDur > 1e-4f && std::abs(SafeDt) > 0.0f) {
                        Anim.NormalizedPhase = std::fmod(Anim.NormalizedPhase + (SafeDt / EffectiveDur), 1.0f);
                        if (Anim.NormalizedPhase < 0.0f) {
                            Anim.NormalizedPhase += 1.0f;
                        }
                    }

                    // Emit deterministic footstep/locomotion notifies when phase crosses threshold.
                    const f32 PlanarSpeed = std::max(Anim.LocomotionSpeedMps, glm::length(QueryVel));
                    if (SafeDt > 0.0f) {
                        for (const AnimNotifyTriggerDesc& Notify : Item.GraphProfile->LocomotionNotifies) {
                            if (PlanarSpeed >= Notify.MinSpeedMps &&
                                DidPhaseCrossThreshold(
                                    PrevNormalizedPhase,
                                    Anim.NormalizedPhase,
                                    Notify.NormalizedPhase
                                )) {
                                State.LocalNotifies.push_back(
                                    AnimNotifyEvent{
                                        .Entity = Item.Entity,
                                        .EventName = Notify.EventName,
                                        .NormalizedPhase = Anim.NormalizedPhase,
                                        .LocomotionSpeedMps = PlanarSpeed,
                                    }
                                );
                            }
                        }
                    }

                    // Multi-clip pose accumulation across non-zero 2D blend weights.
                    bool InitializedAccum = false;
                    f32 AccumWeight = 0.0f;
                    for (usize SIdx = 0; SIdx < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size());
                         ++SIdx) {
                        const f32 W = Scratch.BlendWeights[SIdx];
                        if (W <= 1e-4f) {
                            continue;
                        }
                        const EvalSampleInput& SIn = Item.GraphSamples2D[SIdx];
                        const bool IsStationary = glm::length(SIn.VelocityLocal) <= 0.1f;
                        const f32 SampleTime = (IsStationary || !SIn.Ref.Clip)
                            ? Anim.CurrentTimeSeconds
                            : (Anim.NormalizedPhase * SIn.Ref.Clip->DurationSeconds);

                        if (!InitializedAccum) {
                            SampleResolvedClip(
                                Skel,
                                SIn.Ref,
                                SampleTime,
                                true,
                                Run.LocalPoses,
                                Scratch,
                                &Scratch.ClipMorphScratch
                            );
                            AccumWeight = W;
                            InitializedAccum = true;
                        } else {
                            SampleResolvedClip(Skel, SIn.Ref, SampleTime, true, Scratch.PoseA, Scratch, nullptr);
                            const f32 NewAccum = AccumWeight + W;
                            const f32 Alpha = W / std::max(1e-6f, NewAccum);
                            BlendLocalPoses(Run.LocalPoses, Scratch.PoseA, Alpha, Scratch.PoseB);
                            Run.LocalPoses.swap(Scratch.PoseB);
                            AccumWeight = NewAccum;
                        }
                    }
                    if (!InitializedAccum) {
                        InitializeBindPose(Skel, Run.LocalPoses);
                    }
                } else {
                    const f32 PrevStateTime = std::max(0.0f, Run.StateLocalTimeSeconds - SafeDt);
                    SampleResolvedClip(
                        Skel,
                        Item.ActiveStateClip,
                        Run.StateLocalTimeSeconds,
                        Item.ActiveStateLooping,
                        Run.LocalPoses,
                        Scratch,
                        &Scratch.ClipMorphScratch
                    );
                    if (Item.ActiveStateExtractsRootMotion) {
                        ExtractRootThisTick = true;
                    }
                    RootMotionClipRef = Item.ActiveStateClip;
                    RootPrevEvalTime = PrevStateTime;
                    RootCurrEvalTime = Run.StateLocalTimeSeconds;
                    RootLooping = Item.ActiveStateLooping;
                    CheckStateOnFinish = !Item.ActiveStateLooping && !Item.ActiveStateOnFinish.empty();
                    if (Item.ActiveStateClip.Clip) {
                        State.LastActiveClipPath = Item.ActiveStateClip.Clip->LogicalPath;
                    }
                }
            } else {
                // Standard M4-compatible 1D LocomotionBlend (with cross-rig retargeting + snapshot
                // fade).
                const f32 WalkDur = (Item.WalkClip.Clip && Item.WalkClip.Clip->DurationSeconds > 0.05f)
                    ? Item.WalkClip.Clip->DurationSeconds
                    : 1.0f;
                const f32 RunDur = (Item.RunClip.Clip && Item.RunClip.Clip->DurationSeconds > 0.05f)
                    ? Item.RunClip.Clip->DurationSeconds
                    : 0.65f;
                const f32 WalkRef = std::max(0.2f, Anim.WalkReferenceSpeedMps);
                const f32 RunRef = std::max(WalkRef + 0.2f, Anim.RunReferenceSpeedMps);
                const f32 RunRatio = std::clamp((Anim.LocomotionSpeedMps - WalkRef) / (RunRef - WalkRef), 0.0f, 1.0f);
                const f32 EffectiveCycleDur = glm::mix(WalkDur, RunDur, RunRatio);
                if (EffectiveCycleDur > 1e-4f && std::abs(SafeDt) > 0.0f) {
                    Anim.NormalizedPhase = std::fmod(Anim.NormalizedPhase + (SafeDt / EffectiveCycleDur), 1.0f);
                    if (Anim.NormalizedPhase < 0.0f) {
                        Anim.NormalizedPhase += 1.0f;
                    }
                }

                if (Item.ActiveStateClip.Clip && Run.ActiveState != LocomotionAnimState::Grounded &&
                    Run.ActiveState != LocomotionAnimState::Jumping) {
                    const f32 PrevStateTime = std::max(0.0f, Run.StateLocalTimeSeconds - SafeDt);
                    SampleResolvedClip(
                        Skel,
                        Item.ActiveStateClip,
                        Run.StateLocalTimeSeconds,
                        Item.ActiveStateLooping,
                        Run.LocalPoses,
                        Scratch,
                        &Scratch.ClipMorphScratch
                    );
                    if (Item.ActiveStateExtractsRootMotion) {
                        ExtractRootThisTick = true;
                    }
                    RootMotionClipRef = Item.ActiveStateClip;
                    RootPrevEvalTime = PrevStateTime;
                    RootCurrEvalTime = Run.StateLocalTimeSeconds;
                    RootLooping = Item.ActiveStateLooping;
                    CheckStateOnFinish = !Item.ActiveStateLooping && !Item.ActiveStateOnFinish.empty();
                    State.LastActiveClipPath = Item.ActiveStateClip.Clip->LogicalPath;
                } else if (Run.ActiveState == LocomotionAnimState::CustomState && Item.OverrideClip.Clip) {
                    SampleResolvedClip(
                        Skel,
                        Item.OverrideClip,
                        Anim.CurrentTimeSeconds,
                        true,
                        Run.LocalPoses,
                        Scratch,
                        &Scratch.ClipMorphScratch
                    );
                    State.LastActiveClipPath = Item.OverrideClip.Clip->LogicalPath;
                } else if (Run.ActiveState == LocomotionAnimState::Jumping && Item.JumpClip.Clip) {
                    SampleResolvedClip(
                        Skel,
                        Item.JumpClip,
                        Run.StateLocalTimeSeconds,
                        Anim.Looping,
                        Run.LocalPoses,
                        Scratch,
                        &Scratch.ClipMorphScratch
                    );
                    State.LastActiveClipPath = Item.JumpClip.Clip->LogicalPath;
                } else {
                    const f32 Speed =
                        std::isfinite(Anim.LocomotionSpeedMps) ? std::max(0.0f, Anim.LocomotionSpeedMps) : 0.0f;
                    if (Speed <= 0.05f || (!Item.WalkClip.Clip && !Item.RunClip.Clip)) {
                        SampleResolvedClip(
                            Skel,
                            Item.IdleClip,
                            Anim.CurrentTimeSeconds,
                            true,
                            Run.LocalPoses,
                            Scratch,
                            &Scratch.ClipMorphScratch
                        );
                    } else if (Speed <= WalkRef) {
                        const f32 Alpha = std::clamp(Speed / WalkRef, 0.0f, 1.0f);
                        SampleResolvedClip(
                            Skel,
                            Item.IdleClip,
                            Anim.CurrentTimeSeconds,
                            true,
                            Scratch.PoseA,
                            Scratch,
                            &Scratch.ClipMorphScratch
                        );
                        if (Item.WalkClip.Clip) {
                            const f32 WalkTime = Anim.NormalizedPhase * Item.WalkClip.Clip->DurationSeconds;
                            SampleResolvedClip(Skel, Item.WalkClip, WalkTime, true, Scratch.PoseB, Scratch, nullptr);
                            BlendLocalPoses(Scratch.PoseA, Scratch.PoseB, Alpha, Run.LocalPoses);
                        } else {
                            Run.LocalPoses = Scratch.PoseA;
                        }
                    } else {
                        const f32 Alpha = std::clamp((Speed - WalkRef) / (RunRef - WalkRef), 0.0f, 1.0f);
                        if (Item.WalkClip.Clip) {
                            const f32 WalkTime = Anim.NormalizedPhase * Item.WalkClip.Clip->DurationSeconds;
                            SampleResolvedClip(Skel, Item.WalkClip, WalkTime, true, Scratch.PoseA, Scratch, nullptr);
                        } else {
                            InitializeBindPose(Skel, Scratch.PoseA);
                        }
                        if (Item.RunClip.Clip) {
                            const f32 RunTime = Anim.NormalizedPhase * Item.RunClip.Clip->DurationSeconds;
                            SampleResolvedClip(Skel, Item.RunClip, RunTime, true, Scratch.PoseB, Scratch, nullptr);
                        } else {
                            Scratch.PoseB = Scratch.PoseA;
                        }
                        BlendLocalPoses(Scratch.PoseA, Scratch.PoseB, Alpha, Run.LocalPoses);
                    }
                }
            }

            // Extract Root Motion translation + yaw deltas on Hips & lock horizontal offset out of visual pose!
            if (ExtractRootThisTick && RootMotionClipRef.Clip) {
                const f32 ClipDur = std::max(0.0f, RootMotionClipRef.Clip->DurationSeconds);
                const core::Quat HipsTPoseRot =
                    State.Joints.HasHipsTPose ? State.Joints.HipsTPoseModelRot : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                // Clip-start (t = 0) Hips yaw: the character root has already turned by every yaw delta
                // extracted since that point, so each sampled translation segment must be re-based from
                // the clip's authoring frame into the current (already rotated) character frame.
                if (!State.RootYawBaseValid || !SameOwner(State.RootYawBaseClip, RootMotionClipRef.Clip) ||
                    !SameOwner(State.RootYawBaseRigPair, RootMotionClipRef.RigPair)) {
                    SampleResolvedClip(Skel, RootMotionClipRef, 0.0f, false, Scratch.PoseC, Scratch);
                    State.RootYawBaseRad = ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Scratch.PoseC);
                    State.RootYawBaseClip = RootMotionClipRef.Clip;
                    State.RootYawBaseRigPair = RootMotionClipRef.RigPair;
                    State.RootYawBaseValid = true;
                }
                const f32 YBase = State.RootYawBaseRad;
                const core::Vec3 UpAxis{0.0f, 1.0f, 0.0f};
                // Clip-frame deltas are exact in the clip's authoring frame. At segment start the character
                // frame is already turned by (SegmentStartYaw - YBase) relative to that frame, so rotate back.
                const auto RebaseSegment = [&](const core::Vec3& ClipDelta, f32 SegmentStartYaw) -> core::Vec3 {
                    return glm::angleAxis(-WrapAnglePi(SegmentStartYaw - YBase), UpAxis) * ClipDelta;
                };

                core::Vec3 TotalDelta{0.0f, 0.0f, 0.0f};
                f32 TotalYawDelta = 0.0f;
                if (ClipDur > 1e-4f && SafeDt > 0.0f) {
                    if (RootLooping) {
                        f32 T0 = std::fmod(RootPrevEvalTime, ClipDur);
                        if (T0 < 0.0f) {
                            T0 += ClipDur;
                        }
                        f32 T1 = std::fmod(RootCurrEvalTime, ClipDur);
                        if (T1 < 0.0f) {
                            T1 += ClipDur;
                        }
                        SampleResolvedClip(Skel, RootMotionClipRef, T0, false, Scratch.PoseA, Scratch);
                        const core::Vec3 P0 = ExtractHipsTranslationFromPose(Skel, State.Joints.Hips, Scratch.PoseA);
                        const f32 Y0 = ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Scratch.PoseA);
                        if (T1 >= T0) {
                            const core::Vec3 P1 =
                                ExtractHipsTranslationFromPose(Skel, State.Joints.Hips, Run.LocalPoses);
                            const f32 Y1 =
                                ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Run.LocalPoses);
                            TotalDelta = RebaseSegment(P1 - P0, Y0);
                            TotalYawDelta = WrapAnglePi(Y1 - Y0);
                        } else {
                            // Loop wrap: [T0 -> End] continues the previous cycle, [Start -> T1] begins a new
                            // cycle whose authoring frame is the old one turned by the full-cycle yaw.
                            SampleResolvedClip(Skel, RootMotionClipRef, ClipDur, false, Scratch.PoseB, Scratch);
                            SampleResolvedClip(Skel, RootMotionClipRef, 0.0f, false, Scratch.PoseC, Scratch);
                            const core::Vec3 PEnd =
                                ExtractHipsTranslationFromPose(Skel, State.Joints.Hips, Scratch.PoseB);
                            const core::Vec3 PStart =
                                ExtractHipsTranslationFromPose(Skel, State.Joints.Hips, Scratch.PoseC);
                            const core::Vec3 P1 =
                                ExtractHipsTranslationFromPose(Skel, State.Joints.Hips, Run.LocalPoses);
                            const f32 YEnd =
                                ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Scratch.PoseB);
                            const f32 YStart =
                                ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Scratch.PoseC);
                            const f32 Y1 =
                                ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Run.LocalPoses);
                            const f32 TailYaw = WrapAnglePi(YEnd - Y0);
                            const core::Vec3 TailDelta = RebaseSegment(PEnd - P0, Y0);
                            // The new cycle's authoring frame sits TailYaw ahead of this tick's character
                            // frame (the tail turn is applied by the same root update).
                            const core::Vec3 HeadDelta =
                                glm::angleAxis(TailYaw, UpAxis) * RebaseSegment(P1 - PStart, YStart);
                            TotalDelta = TailDelta + HeadDelta;
                            TotalYawDelta = TailYaw + WrapAnglePi(Y1 - YStart);
                        }
                    } else {
                        const f32 T0 = std::clamp(RootPrevEvalTime, 0.0f, ClipDur);
                        const f32 T1 = std::clamp(RootCurrEvalTime, 0.0f, ClipDur);
                        if (T1 > T0) {
                            SampleResolvedClip(Skel, RootMotionClipRef, T0, false, Scratch.PoseA, Scratch);
                            const core::Vec3 P0 =
                                ExtractHipsTranslationFromPose(Skel, State.Joints.Hips, Scratch.PoseA);
                            const core::Vec3 P1 =
                                ExtractHipsTranslationFromPose(Skel, State.Joints.Hips, Run.LocalPoses);
                            const f32 Y0 = ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Scratch.PoseA);
                            const f32 Y1 =
                                ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Run.LocalPoses);
                            TotalDelta = RebaseSegment(P1 - P0, Y0);
                            TotalYawDelta = WrapAnglePi(Y1 - Y0);
                        }
                    }
                }
                Run.PendingRootMotion.Active = true;
                Run.PendingRootMotion.LocalTranslationDelta += core::Vec3{TotalDelta.x, 0.0f, TotalDelta.z};
                Run.PendingRootMotion.YawDeltaRad += TotalYawDelta;

                const usize HipsU = (State.Joints.Hips >= 0 && std::cmp_less(State.Joints.Hips, Skel.Joints.size()))
                    ? static_cast<usize>(State.Joints.Hips)
                    : (Skel.RootJointIndex < Skel.Joints.size() ? Skel.RootJointIndex : 0u);
                if (HipsU < Run.LocalPoses.size()) {
                    const core::Vec3 CurrHipsModel =
                        ExtractHipsTranslationFromPose(Skel, static_cast<i32>(HipsU), Run.LocalPoses);
                    const core::Vec3 BindHipsModel = ExtractHipsBindModelPos(Skel, HipsU);
                    const core::Vec3 LockModelDelta{
                        BindHipsModel.x - CurrHipsModel.x,
                        0.0f,
                        BindHipsModel.z - CurrHipsModel.z,
                    };
                    Run.LocalPoses[HipsU].Translation +=
                        ModelDeltaToJointLocalDelta(Skel, HipsU, Run.LocalPoses, LockModelDelta);

                    if (ClipDur > 1e-4f) {
                        const f32 YCurr = ExtractHipsYawFromPose(Skel, State.Joints.Hips, HipsTPoseRot, Run.LocalPoses);
                        const f32 RelYaw = WrapAnglePi(YCurr - YBase);
                        if (std::abs(RelYaw) > 1e-4f) {
                            core::Quat ParentRot{1.0f, 0.0f, 0.0f, 0.0f};
                            core::Vec3 UnusedScale{1.0f, 1.0f, 1.0f};
                            EvaluateJointParentChain(Skel, HipsU, Run.LocalPoses, ParentRot, UnusedScale);
                            const core::Quat CurrModelRot = glm::normalize(ParentRot * Run.LocalPoses[HipsU].Rotation);
                            const core::Quat LockedModelRot =
                                glm::normalize(glm::angleAxis(-RelYaw, core::Vec3{0.0f, 1.0f, 0.0f}) * CurrModelRot);
                            Run.LocalPoses[HipsU].Rotation = glm::normalize(glm::inverse(ParentRot) * LockedModelRot);
                        }
                    }
                }
            }

            // Transition out of non-looping AnimGraph states (e.g. Rolling -> Grounded) when clip finishes.
            if (CheckStateOnFinish && Item.ActiveStateClip.Clip && SafeDt > 0.0f) {
                const f32 ClipDur = std::max(0.0f, Item.ActiveStateClip.Clip->DurationSeconds);
                if (ClipDur > 1e-4f && Run.StateLocalTimeSeconds >= ClipDur) {
                    const std::string FinishedName =
                        (Run.ActiveState == LocomotionAnimState::CustomState && !Run.ActiveCustomStateName.empty())
                        ? Run.ActiveCustomStateName
                        : std::string(LocomotionAnimStateToKey(Run.ActiveState));
                    State.LocalNotifies.push_back(
                        AnimNotifyEvent{
                            .Entity = Item.Entity,
                            .EventName = "StateFinished:" + FinishedName,
                            .NormalizedPhase = 1.0f,
                            .LocomotionSpeedMps = Anim.LocomotionSpeedMps,
                        }
                    );
                    if (Item.ActiveStateOnFinish == "Grounded") {
                        Anim.LocomotionState = LocomotionAnimState::Grounded;
                        Anim.CustomStateName.clear();
                    } else if (Item.ActiveStateOnFinish == "Jumping") {
                        Anim.LocomotionState = LocomotionAnimState::Jumping;
                        Anim.CustomStateName.clear();
                    } else {
                        Anim.LocomotionState = LocomotionAnimState::CustomState;
                        Anim.CustomStateName = Item.ActiveStateOnFinish;
                    }
                }
            }

            // Crossfade from FrozenTransitionPose when inside transition window.
            const f32 BlendDur = std::max(0.0f, Anim.StateBlendDuration);
            if (!Run.FrozenTransitionPose.empty() && Run.FrozenTransitionPose.size() == Run.LocalPoses.size() &&
                BlendDur > 1e-4f && Run.StateTransitionElapsed < BlendDur) {
                const f32 CrossAlpha = std::clamp(Run.StateTransitionElapsed / BlendDur, 0.0f, 1.0f);
                BlendLocalPoses(Run.FrozenTransitionPose, Run.LocalPoses, CrossAlpha, Scratch.PoseD);
                Run.LocalPoses.swap(Scratch.PoseD);
            }

            // Upper-body masked or additive layer blend (e.g. waving / aiming / hit recoil while
            // moving), including automatic action-change reset & one-shot completion!
            if (Anim.UpperBodyAction.empty() || Anim.UpperBodyWeight <= 1e-3f) {
                Run.ActiveUpperBodyAction.clear();
                Anim.UpperBodyTimeSeconds = 0.0f;
            } else if (Item.UpperLayerClip.Clip) {
                const f32 LayerDur = std::max(0.0f, Item.UpperLayerClip.Clip->DurationSeconds);
                if (Anim.UpperBodyAction != Run.ActiveUpperBodyAction) {
                    if (!Item.UpperLayerLooping && LayerDur > 1e-4f && Anim.UpperBodyTimeSeconds >= LayerDur) {
                        Anim.UpperBodyTimeSeconds = 0.0f;
                    }
                    Run.ActiveUpperBodyAction = Anim.UpperBodyAction;
                }
                Anim.UpperBodyTimeSeconds += SafeDt;
                if (Item.UpperLayerLooping && std::abs(Anim.UpperBodyTimeSeconds) > 86400.0f) {
                    Anim.UpperBodyTimeSeconds = std::fmod(Anim.UpperBodyTimeSeconds, 3600.0f);
                }
                BuildUpperBodyBoneMask(
                    Skel,
                    State.Avatar.get(),
                    Item.UpperSpineFeather,
                    Item.UpperChestFeather,
                    Scratch.BoneMask
                );
                SampleResolvedClip(
                    Skel,
                    Item.UpperLayerClip,
                    Anim.UpperBodyTimeSeconds,
                    Item.UpperLayerLooping,
                    Scratch.PoseC,
                    Scratch,
                    nullptr
                );
                std::span<const JointLocalTransform> AdditiveRef{};
                if (Item.UpperLayerAdditive) {
                    SampleResolvedClip(Skel, Item.UpperLayerClip, 0.0f, false, Scratch.PoseD, Scratch, nullptr);
                    AdditiveRef = Scratch.PoseD;
                }
                ApplyUpperBodyLayerBlend(
                    Skel,
                    Scratch.PoseC,
                    Scratch.BoneMask,
                    Anim.UpperBodyWeight,
                    Item.UpperLayerAdditive,
                    Run.LocalPoses,
                    AdditiveRef
                );
                if (!Item.UpperLayerLooping && SafeDt > 0.0f && LayerDur > 1e-4f &&
                    Anim.UpperBodyTimeSeconds >= LayerDur) {
                    State.LocalNotifies.push_back(
                        AnimNotifyEvent{
                            .Entity = Item.Entity,
                            .EventName = "UpperBodyFinished:" + Anim.UpperBodyAction,
                            .NormalizedPhase = 1.0f,
                            .LocomotionSpeedMps = Anim.LocomotionSpeedMps,
                        }
                    );
                    Anim.UpperBodyAction.clear();
                    Anim.UpperBodyWeight = 0.0f;
                    Anim.UpperBodyTimeSeconds = 0.0f;
                    Run.ActiveUpperBodyAction.clear();
                }
            }

            // M8 M3: MMD append bones and IK (PMX-converted skeletons only), in the rig's deform order.
            if (!Skel.MmdRig.IsEmpty()) {
                SolveMmdRig(Skel, MmdIkEnabledScratch, Run.LocalPoses, MmdWorkerScratch, &State.MmdStats);
            }

            // Apply vertical Pelvis height compensation in model space (accounting for parent rot/scale)
            // before forward kinematics & Foot IK!
            // Foot placement targets come from FootPlacementComponent telemetry, written by the runtime ground probe
            // (which also fades them out when the component is disabled, so they are applied regardless of Enabled).
            const FootPlacementComponent* Foot = Item.FootComp;
            f32 AppliedPelvisOffset = 0.0f;
            if (Foot != nullptr && std::isfinite(Foot->PelvisHeightOffsetM) &&
                std::abs(Foot->PelvisHeightOffsetM) > 1e-4f) {
                const i32 HipsIdx = State.Joints.Hips;
                if (HipsIdx >= 0 && std::cmp_less(HipsIdx, Run.LocalPoses.size())) {
                    const f32 MaxDrop = std::max(0.0f, Foot->MaxPelvisDropM + 0.17f);
                    const f32 MaxRaise = std::max(0.0f, Foot->MaxPelvisRaiseM);
                    AppliedPelvisOffset = std::clamp(Foot->PelvisHeightOffsetM, -MaxDrop, MaxRaise);
                    const auto HipsU = static_cast<usize>(HipsIdx);
                    Run.LocalPoses[HipsU].Translation += ModelDeltaToJointLocalDelta(
                        Skel,
                        HipsU,
                        Run.LocalPoses,
                        core::Vec3{0.0f, AppliedPelvisOffset, 0.0f}
                    );
                }
            }

            ComputeModelAndSkinningMatrices(
                Skel,
                Run.LocalPoses,
                Run.ModelSpaceMatrices,
                State.SkinningMatrices,
                Scratch.VisitState
            );

            // Foot Placement IK (with outward knee pole swivel + ankle ground normal alignment,
            // preserving authored clip swing-foot lift above sole height during locomotion).
            if (Foot != nullptr && Foot->Active && Foot->Weight > 1e-3f) {
                const f32 SwivelRad = glm::radians(Foot->KneeSwivelAngleDeg);
                const f32 SinSwivel = std::sin(SwivelRad);
                const f32 CosSwivel = std::cos(SwivelRad);
                const f32 SoleH = std::max(0.0f, Foot->SoleHeightM);

                if (State.Joints.LeftThigh >= 0 && State.Joints.LeftCalf >= 0 && State.Joints.LeftFoot >= 0) {
                    core::Vec3 LeftTargetPos = Foot->LeftFootTargetModel;
                    if (std::cmp_less(State.Joints.LeftFoot, Run.ModelSpaceMatrices.size())) {
                        const f32 AnimFootY = Run.ModelSpaceMatrices[static_cast<usize>(State.Joints.LeftFoot)][3].y -
                            AppliedPelvisOffset;
                        const f32 ClipSwingLift = std::max(0.0f, AnimFootY - SoleH);
                        LeftTargetPos.y += ClipSwingLift;
                    }
                    SolveTwoBoneIk(
                        Skel,
                        Run.LocalPoses,
                        Run.ModelSpaceMatrices,
                        State.SkinningMatrices,
                        TwoBoneIkTarget{
                            .Enabled = true,
                            .RootJointIndex = State.Joints.LeftThigh,
                            .MidJointIndex = State.Joints.LeftCalf,
                            .EndJointIndex = State.Joints.LeftFoot,
                            .TargetModelPos = LeftTargetPos,
                            .PoleVectorModelDir = core::Vec3{SinSwivel, 0.0f, CosSwivel},
                            .Weight = Foot->Weight,
                            .AlignEndNormal = true,
                            .TargetEndModelNormal = Foot->LeftFootNormalModel,
                        },
                        &Scratch.VisitState
                    );
                }
                if (State.Joints.RightThigh >= 0 && State.Joints.RightCalf >= 0 && State.Joints.RightFoot >= 0) {
                    core::Vec3 RightTargetPos = Foot->RightFootTargetModel;
                    if (std::cmp_less(State.Joints.RightFoot, Run.ModelSpaceMatrices.size())) {
                        const f32 AnimFootY = Run.ModelSpaceMatrices[static_cast<usize>(State.Joints.RightFoot)][3].y -
                            AppliedPelvisOffset;
                        const f32 ClipSwingLift = std::max(0.0f, AnimFootY - SoleH);
                        RightTargetPos.y += ClipSwingLift;
                    }
                    SolveTwoBoneIk(
                        Skel,
                        Run.LocalPoses,
                        Run.ModelSpaceMatrices,
                        State.SkinningMatrices,
                        TwoBoneIkTarget{
                            .Enabled = true,
                            .RootJointIndex = State.Joints.RightThigh,
                            .MidJointIndex = State.Joints.RightCalf,
                            .EndJointIndex = State.Joints.RightFoot,
                            .TargetModelPos = RightTargetPos,
                            .PoleVectorModelDir = core::Vec3{-SinSwivel, 0.0f, CosSwivel},
                            .Weight = Foot->Weight,
                            .AlignEndNormal = true,
                            .TargetEndModelNormal = Foot->RightFootNormalModel,
                        },
                        &Scratch.VisitState
                    );
                }
            }

            // Look-At IK (LookAtIkComponent) and generic 2-Bone Hand IK (HandIkComponent).
            if (const LookAtIkComponent* LookAt = Item.LookAtComp;
                LookAt != nullptr && LookAt->Enabled && LookAt->Weight > 1e-3f && State.Joints.Head >= 0) {
                const core::DVec3 WorldDelta = LookAt->TargetWorld.OffsetFrom(Item.EntityWorldPos);
                const core::Vec3 RelWorld{
                    static_cast<f32>(WorldDelta.x),
                    static_cast<f32>(WorldDelta.y),
                    static_cast<f32>(WorldDelta.z)
                };
                const core::Vec3 InvScale{
                    (std::abs(Item.EntityWorldScale.x) > 1e-4f) ? (1.0f / Item.EntityWorldScale.x) : 1.0f,
                    (std::abs(Item.EntityWorldScale.y) > 1e-4f) ? (1.0f / Item.EntityWorldScale.y) : 1.0f,
                    (std::abs(Item.EntityWorldScale.z) > 1e-4f) ? (1.0f / Item.EntityWorldScale.z) : 1.0f,
                };
                const core::Vec3 TargetModel = (glm::inverse(Item.EntityWorldRot) * RelWorld) * InvScale;

                SolveLookAtIk(
                    Skel,
                    Run.LocalPoses,
                    Run.ModelSpaceMatrices,
                    State.SkinningMatrices,
                    LookAtIkTarget{
                        .Enabled = true,
                        .UpperChestJointIndex = State.Joints.UpperChest,
                        .NeckJointIndex = State.Joints.Neck,
                        .HeadJointIndex = State.Joints.Head,
                        .LeftEyeJointIndex = State.Joints.LeftEye,
                        .RightEyeJointIndex = State.Joints.RightEye,
                        .TargetModelPos = TargetModel,
                        .Weight = LookAt->Weight,
                        .MaxYawRad = glm::radians(LookAt->MaxYawDeg),
                        .MaxPitchRad = glm::radians(LookAt->MaxPitchDeg),
                        .HasHeadTPoseModelRotation = State.Joints.HasHeadTPose,
                        .HeadTPoseModelRotation = State.Joints.HeadTPoseModelRot,
                    },
                    &Scratch.VisitState
                );
            }

            if (const HandIkComponent* Hand = Item.HandComp; Hand != nullptr && Hand->Enabled && Hand->Weight > 1e-3f) {
                const f32 LPoleLen = glm::length(Hand->LeftPoleModel);
                const core::Vec3 LPoleUnit = (LPoleLen > 1e-4f) ? (Hand->LeftPoleModel / LPoleLen)
                                                                : glm::normalize(core::Vec3{0.45f, -0.80f, -0.38f});
                const f32 RPoleLen = glm::length(Hand->RightPoleModel);
                const core::Vec3 RPoleUnit = (RPoleLen > 1e-4f) ? (Hand->RightPoleModel / RPoleLen)
                                                                : glm::normalize(core::Vec3{-0.45f, -0.80f, -0.38f});

                if (State.Joints.LeftUpperArm >= 0 && State.Joints.LeftLowerArm >= 0 && State.Joints.LeftHand >= 0) {
                    SolveTwoBoneIk(
                        Skel,
                        Run.LocalPoses,
                        Run.ModelSpaceMatrices,
                        State.SkinningMatrices,
                        TwoBoneIkTarget{
                            .Enabled = true,
                            .RootJointIndex = State.Joints.LeftUpperArm,
                            .MidJointIndex = State.Joints.LeftLowerArm,
                            .EndJointIndex = State.Joints.LeftHand,
                            .TargetModelPos = Hand->LeftTargetModel,
                            .PoleVectorModelDir = LPoleUnit,
                            .Weight = Hand->Weight,
                        },
                        &Scratch.VisitState
                    );
                }
                if (State.Joints.RightUpperArm >= 0 && State.Joints.RightLowerArm >= 0 && State.Joints.RightHand >= 0) {
                    SolveTwoBoneIk(
                        Skel,
                        Run.LocalPoses,
                        Run.ModelSpaceMatrices,
                        State.SkinningMatrices,
                        TwoBoneIkTarget{
                            .Enabled = true,
                            .RootJointIndex = State.Joints.RightUpperArm,
                            .MidJointIndex = State.Joints.RightLowerArm,
                            .EndJointIndex = State.Joints.RightHand,
                            .TargetModelPos = Hand->RightTargetModel,
                            .PoleVectorModelDir = RPoleUnit,
                            .Weight = Hand->Weight,
                        },
                        &Scratch.VisitState
                    );
                }
            }
        }
    }

    // SpringBone secondary physics: after animgraph / IK pose evaluation, before the palette is consumed.
    if (Item.SpringComp != nullptr && Item.SpringTuning != nullptr) {
        const bool RagdollActive =
            HoldRagdollPose || (Item.Animator != nullptr && Run.ActiveState == LocomotionAnimState::Ragdoll);
        if (RagdollActive) {
            ResetSpringBoneSimulation(Run.SpringSim);
        } else {
            const SpringBoneComponent& Spring = *Item.SpringComp;
            const auto SafeScale = [](f32 Val) noexcept {
                return std::isfinite(Val) ? Val : 1.0f;
            };
            StepSpringBones(
                Skel,
                *Item.SpringTuning,
                SpringBoneStepInput{
                    .DeltaSeconds = DeltaSeconds,
                    .TickSeconds = Item.TickDeltaSeconds,
                    .SimTimeSeconds = Item.SpringSimTimeSeconds,
                    .EntityWorldPos = Item.EntityWorldPos,
                    .EntityWorldRot = Item.EntityWorldRot,
                    .EntityUniformScale = Item.EntityWorldScale.y,
                    .WindScale = SafeScale(Spring.WindScale),
                    .StiffnessScale = std::max(0.0f, SafeScale(Spring.StiffnessScale)),
                    .GravityScale = SafeScale(Spring.GravityScale),
                    .DragScale = std::max(0.0f, SafeScale(Spring.DragScale)),
                },
                Run.LocalPoses,
                Run.ModelSpaceMatrices,
                State.SkinningMatrices,
                State.SpringRig,
                Run.SpringSim
            );
        }
    }

    // Merge animated MorphWeights channels + ExpressionComponent preset weights.
    for (const ActiveMorphWeightEntry& ClipMorph : Scratch.ClipMorphScratch) {
        AccumulateMorphWeight(
            State.ActiveMorphWeights,
            ClipMorph.MeshLogicalPath,
            ClipMorph.MorphTargetName,
            ClipMorph.MorphTargetIndex,
            ClipMorph.Weight
        );
    }

    if (Item.ExprComp != nullptr) {
        ExpressionComponent& Expr = *Item.ExprComp;
        f32 AutoBlinkWeight = 0.0f;
        if (Expr.AutoBlinkEnabled && !Item.ExternalDrive) {
            const f32 Interval = std::max(0.4f, Expr.BlinkIntervalSec);
            const f32 Duration = std::clamp(Expr.BlinkDurationSec, 0.04f, Interval * 0.5f);
            if ((Item.Animator == nullptr || Item.Animator->Playing) && DeltaSeconds > 0.0f) {
                Expr.BlinkTimerSec = std::fmod(Expr.BlinkTimerSec + DeltaSeconds, Interval);
            }
            if (Expr.BlinkTimerSec < Duration) {
                const f32 BlinkPhase = Expr.BlinkTimerSec / Duration;
                AutoBlinkWeight = std::sin(BlinkPhase * glm::pi<f32>());
            }
        }

        const f32 FinalBlink = std::clamp(std::max(Expr.Blink, AutoBlinkWeight), 0.0f, 1.0f);
        struct PresetSample {
            asset::ExpressionPresetId Id;
            const char* FallbackMorphName;
            f32 Weight;
        };
        const std::array<PresetSample, 11> PresetInputs = {{
            {.Id = asset::ExpressionPresetId::Happy, .FallbackMorphName = "Happy", .Weight = Expr.Happy},
            {.Id = asset::ExpressionPresetId::Angry, .FallbackMorphName = "Angry", .Weight = Expr.Angry},
            {.Id = asset::ExpressionPresetId::Sad, .FallbackMorphName = "Sad", .Weight = Expr.Sad},
            {.Id = asset::ExpressionPresetId::Relaxed, .FallbackMorphName = "Relaxed", .Weight = Expr.Relaxed},
            {.Id = asset::ExpressionPresetId::Surprised, .FallbackMorphName = "Surprised", .Weight = Expr.Surprised},
            {.Id = asset::ExpressionPresetId::Blink, .FallbackMorphName = "Blink", .Weight = FinalBlink},
            {.Id = asset::ExpressionPresetId::Aa, .FallbackMorphName = "Aa", .Weight = Expr.Aa},
            {.Id = asset::ExpressionPresetId::Ih, .FallbackMorphName = "Ih", .Weight = Expr.Ih},
            {.Id = asset::ExpressionPresetId::Ou, .FallbackMorphName = "Ou", .Weight = Expr.Ou},
            {.Id = asset::ExpressionPresetId::Ee, .FallbackMorphName = "Ee", .Weight = Expr.Ee},
            {.Id = asset::ExpressionPresetId::Oh, .FallbackMorphName = "Oh", .Weight = Expr.Oh},
        }};

        for (const PresetSample& Sample : PresetInputs) {
            if (!std::isfinite(Sample.Weight) || Sample.Weight <= 1e-4f) {
                continue;
            }
            const f32 ClampedVal = std::clamp(Sample.Weight, 0.0f, 1.0f);
            const asset::ExpressionBindingDesc* Binding =
                State.Avatar ? State.Avatar->FindExpressionPreset(Sample.Id) : nullptr;
            if (Binding != nullptr && !Binding->MorphBinds.empty()) {
                const f32 EffectiveW = Binding->IsBinary ? ((ClampedVal >= 0.5f) ? 1.0f : 0.0f) : ClampedVal;
                if (EffectiveW <= 1e-4f) {
                    continue;
                }
                for (const asset::MorphTargetBindDesc& Bind : Binding->MorphBinds) {
                    AccumulateMorphWeight(
                        State.ActiveMorphWeights,
                        Bind.MeshLogicalPath,
                        Bind.MorphTargetName,
                        Bind.MorphTargetIndex,
                        EffectiveW * Bind.WeightScale
                    );
                }
            } else {
                // Direct morph-name fallback when mesh lacks explicit VRM expression bindings.
                AccumulateMorphWeight(State.ActiveMorphWeights, {}, Sample.FallbackMorphName, -1, ClampedVal);
            }
        }
    }
}

void CacheHumanoidJointIndices(
    const asset::SkeletonAssetData& Skel,
    const asset::HumanoidAvatarData* Avatar,
    CachedHumanoidJoints& Out
) {
    Out = CachedHumanoidJoints{};
    Out.Resolved = true;
    if (Avatar != nullptr && Avatar->MappedBoneCount() > 0u) {
        Out.Hips = Avatar->FindJointIndex(asset::HumanoidBoneId::Hips);
        if (Out.Hips >= 0) {
            Out.HasHipsTPose = true;
            Out.HipsTPoseModelRot = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].TPoseModelRotation;
        }
        Out.UpperChest = Avatar->FindJointIndex(asset::HumanoidBoneId::UpperChest);
        if (Out.UpperChest < 0) {
            Out.UpperChest = Avatar->FindJointIndex(asset::HumanoidBoneId::Chest);
        }
        Out.Neck = Avatar->FindJointIndex(asset::HumanoidBoneId::Neck);
        Out.Head = Avatar->FindJointIndex(asset::HumanoidBoneId::Head);
        if (Out.Head >= 0) {
            Out.HasHeadTPose = true;
            Out.HeadTPoseModelRot = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].TPoseModelRotation;
        }
        Out.LeftEye = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftEye);
        Out.RightEye = Avatar->FindJointIndex(asset::HumanoidBoneId::RightEye);

        Out.LeftThigh = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftUpperLeg);
        Out.LeftCalf = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftLowerLeg);
        Out.LeftFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftFoot);
        Out.RightThigh = Avatar->FindJointIndex(asset::HumanoidBoneId::RightUpperLeg);
        Out.RightCalf = Avatar->FindJointIndex(asset::HumanoidBoneId::RightLowerLeg);
        Out.RightFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);

        Out.LeftUpperArm = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftUpperArm);
        Out.LeftLowerArm = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftLowerArm);
        Out.LeftHand = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftHand);
        Out.RightUpperArm = Avatar->FindJointIndex(asset::HumanoidBoneId::RightUpperArm);
        Out.RightLowerArm = Avatar->FindJointIndex(asset::HumanoidBoneId::RightLowerArm);
        Out.RightHand = Avatar->FindJointIndex(asset::HumanoidBoneId::RightHand);
    }

    // Legacy M4 fallback names if any core limb was unmapped.
    if (Out.Hips < 0) {
        Out.Hips = Skel.FindJointIndexByName("Hips");
    }
    if (Out.Head < 0) {
        Out.Head = Skel.FindJointIndexByName("Head");
    }
    if (Out.LeftThigh < 0) {
        Out.LeftThigh = Skel.FindJointIndexByName("LeftThigh");
    }
    if (Out.LeftCalf < 0) {
        Out.LeftCalf = Skel.FindJointIndexByName("LeftCalf");
    }
    if (Out.LeftFoot < 0) {
        Out.LeftFoot = Skel.FindJointIndexByName("LeftFoot");
    }
    if (Out.RightThigh < 0) {
        Out.RightThigh = Skel.FindJointIndexByName("RightThigh");
    }
    if (Out.RightCalf < 0) {
        Out.RightCalf = Skel.FindJointIndexByName("RightCalf");
    }
    if (Out.RightFoot < 0) {
        Out.RightFoot = Skel.FindJointIndexByName("RightFoot");
    }
}

}  // namespace

struct AnimationSystem::ImplState {
    world::WorldLifecycleSubscription WorldDestroyedSub;
    std::unordered_map<u64, EntityAnimRuntimeState> RuntimeStates;
    // World whose AnimRuntimeComponents the Find*() queries read (the one last stepped or bound).
    world::World* PoseWorld = nullptr;
    asset::AssetManager* PoseAssets = nullptr;
    std::unordered_map<RetargetPairKey, RetargetRigPairPtr, RetargetPairKeyHasher> RigPairs;
    AnimGraphStore Graphs;
    SpringBoneTuningStore SpringTuning;
    // Tuning snapshot shared read-only by the worker jobs of the current Step().
    SpringBoneTuningParams SpringTuningSnapshot{};
    f64 SpringSimTimeSeconds = 0.0;
    u32 LastSpringEntities = 0;
    u32 LastSpringJoints = 0;
    std::vector<EvalWorkItem> WorkItems;
    std::vector<u64> RequiredPoseEntities;
    std::vector<AnimNotifyEvent> NotifyQueue;

    core::WorldPos64 ViewerWorldPos{0.0, 0.0, 0.0};
    AnimLodThrottleConfig ThrottleConfig{};

    u64 StepsExecuted = 0;
    u32 LastEvaluatedEntities = 0;
    u32 LastThrottledEntities = 0;
    u32 LastEvaluatedJoints = 0;
    f64 LastStepDurationMs = 0.0;

    ResolvedClipRef ResolveClipWithRetarget(
        asset::AssetManager& Assets,
        ClipLeaseSlot& Slot,
        std::string_view LogicalPath,
        const asset::SkeletonAssetData& TargetSkeleton,
        const asset::HumanoidAvatarData* TargetAvatar,
        bool WaitIfLoading
    ) {
        ResolvedClipRef Out{};
        if (LogicalPath.empty()) {
            Slot = ClipLeaseSlot{};
            return Out;
        }

        if (Slot.Path != LogicalPath || !Slot.Lease.IsValid() ||
            Assets.GetAnimationState(Slot.Lease) == asset::AssetLoadState::Unloaded) {
            Slot.Path = std::string(LogicalPath);
            Slot.Lease = Assets.AdoptLease(
                WaitIfLoading ? Assets.LoadAnimationSync(LogicalPath) : Assets.RequestAnimationAsync(LogicalPath)
            );
            Slot.CachedSourceAvatarPath.clear();
            Slot.CachedSourceAvatar.reset();
            Slot.CachedRigPair.reset();
        } else if (WaitIfLoading && Assets.GetAnimationState(Slot.Lease) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        if (!Slot.Lease.IsValid()) {
            return Out;
        }
        Out.Clip = Assets.GetAnimation(Slot.Lease);
        if (!Out.Clip || Out.Clip->SourceAvatarPath.empty() || TargetAvatar == nullptr) {
            return Out;
        }

        // Cache SourceAvatar per ClipLeaseSlot (only re-querying if unresolved while skeleton loads).
        bool AvatarUnresolved = false;
        if (Slot.CachedSourceAvatar) {
            for (const asset::HumanoidBoneMapping& Bone : Slot.CachedSourceAvatar->Bones) {
                if (!Bone.JointName.empty() && Bone.JointIndex < 0) {
                    AvatarUnresolved = true;
                    break;
                }
            }
        }
        if (!Slot.CachedSourceAvatar || Slot.CachedSourceAvatarPath != Out.Clip->SourceAvatarPath || AvatarUnresolved) {
            Slot.CachedSourceAvatarPath = Out.Clip->SourceAvatarPath;
            Slot.CachedSourceAvatar = Assets.FindOrLoadAvatar(Out.Clip->SourceAvatarPath);
            Slot.CachedRigPair.reset();
        }

        const asset::HumanoidAvatarPtr& SrcAvatar = Slot.CachedSourceAvatar;
        if (!SrcAvatar || SrcAvatar->SkeletonLogicalPath.empty()) {
            return Out;
        }
        if (SrcAvatar->SkeletonLogicalPath == TargetSkeleton.LogicalPath) {
            return Out;
        }

        if (Slot.SourceSkeletonPath != SrcAvatar->SkeletonLogicalPath || !Slot.SourceSkeletonLease.IsValid() ||
            Assets.GetSkeletonState(Slot.SourceSkeletonLease) == asset::AssetLoadState::Unloaded) {
            Slot.SourceSkeletonPath = SrcAvatar->SkeletonLogicalPath;
            Slot.SourceSkeletonLease = Assets.AdoptLease(
                WaitIfLoading ? Assets.LoadSkeletonSync(SrcAvatar->SkeletonLogicalPath)
                              : Assets.RequestSkeletonAsync(SrcAvatar->SkeletonLogicalPath)
            );
            Slot.CachedRigPair.reset();
        } else if (
            WaitIfLoading && Assets.GetSkeletonState(Slot.SourceSkeletonLease) == asset::AssetLoadState::Loading
        ) {
            Assets.WaitAllPending();
        }

        if (Slot.SourceSkeletonLease.IsValid()) {
            Out.SourceSkeleton = Assets.GetSkeleton(Slot.SourceSkeletonLease);
        }
        if (!Out.SourceSkeleton) {
            return Out;
        }

        // Re-resolve SrcAvatar once its SourceSkeleton finishes async loading.
        if (AvatarUnresolved) {
            Slot.CachedSourceAvatar = Assets.FindOrLoadAvatar(Out.Clip->SourceAvatarPath);
            Slot.CachedRigPair.reset();
        }

        if (Slot.CachedRigPair && Slot.CachedSourceSkeletonHash == Out.SourceSkeleton->ContentHash &&
            Slot.CachedTargetSkeletonHash == TargetSkeleton.ContentHash && Slot.CachedTargetAvatarPtr == TargetAvatar) {
            Out.RigPair = Slot.CachedRigPair;
            return Out;
        }

        const RetargetPairKey PairKey{
            .SourceSkeletonHash = Out.SourceSkeleton->ContentHash,
            .TargetSkeletonHash = TargetSkeleton.ContentHash,
        };
        if (const auto FoundPair = RigPairs.find(PairKey); FoundPair != RigPairs.end()) {
            Out.RigPair = FoundPair->second;
        } else {
            auto Built = std::make_shared<const RetargetRigPair>(
                BuildRetargetRigPair(Out.SourceSkeleton.get(), *Slot.CachedSourceAvatar, TargetSkeleton, *TargetAvatar)
            );
            RigPairs.emplace(PairKey, Built);
            Out.RigPair = std::move(Built);
        }

        Slot.CachedSourceSkeletonHash = Out.SourceSkeleton->ContentHash;
        Slot.CachedTargetSkeletonHash = TargetSkeleton.ContentHash;
        Slot.CachedTargetAvatarPtr = TargetAvatar;
        Slot.CachedRigPair = Out.RigPair;
        return Out;
    }

    [[nodiscard]] const EntityAnimRuntimeState* FindResolvedState(world::EntityId Entity) const noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const auto Found = RuntimeStates.find(Entity.Pack64());
        if (Found == RuntimeStates.end()) {
            return nullptr;
        }
        if (Found->second.MasterPoseEntity.IsValid() && Found->second.MasterPoseEntity != Entity) {
            const auto MasterIt = RuntimeStates.find(Found->second.MasterPoseEntity.Pack64());
            if (MasterIt != RuntimeStates.end()) {
                return &MasterIt->second;
            }
        }
        return &Found->second;
    }
};

AnimationSystem::AnimationSystem()
    : Impl(std::make_unique<ImplState>()) {}

AnimationSystem::~AnimationSystem() {
    if (Impl) {
        Impl->WorldDestroyedSub.Reset();
        Impl->RuntimeStates.clear();
    }
}

void AnimationSystem::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<SkeletalMeshComponent>();
    TargetWorld.RegisterComponent<AnimatorComponent>();
    TargetWorld.RegisterComponent<FootPlacementComponent>();
    TargetWorld.RegisterComponent<LookAtIkComponent>();
    TargetWorld.RegisterComponent<HandIkComponent>();
    TargetWorld.RegisterComponent<ExpressionComponent>();
    TargetWorld.RegisterComponent<SocketAttachmentComponent>();
    TargetWorld.RegisterComponent<SpringBoneComponent>();
    TargetWorld.RegisterComponent<AnimRuntimeComponent>();
}

void AnimationSystem::BindWorldLifecycle(world::World& TargetWorld) {
    if (!Impl) {
        return;
    }
    Impl->PoseWorld = &TargetWorld;
    Impl->WorldDestroyedSub = TargetWorld.SubscribeEntityDestroyed(
        [this](world::World& /*SourceWorld*/, world::EntityId DestroyedEntity, const core::Uuid& /*Id*/) {
            if (Impl) {
                Impl->RuntimeStates.erase(DestroyedEntity.Pack64());
            }
        }
    );
}

void AnimationSystem::ResetCaches() {
    if (Impl) {
        Impl->RuntimeStates.clear();
        Impl->RigPairs.clear();
        Impl->WorkItems.clear();
        Impl->RequiredPoseEntities.clear();
        Impl->NotifyQueue.clear();
        Impl->LastEvaluatedEntities = 0;
        Impl->LastThrottledEntities = 0;
        Impl->LastEvaluatedJoints = 0;
        Impl->LastSpringEntities = 0;
        Impl->LastSpringJoints = 0;
    }
}

void AnimationSystem::ResetState() {
    ResetCaches();
    if (Impl) {
        Impl->SpringSimTimeSeconds = 0.0;
    }
}

AnimGraphStore& AnimationSystem::GetGraphStore() noexcept {
    return Impl->Graphs;
}

const AnimGraphStore& AnimationSystem::GetGraphStore() const noexcept {
    return Impl->Graphs;
}

SpringBoneTuningStore& AnimationSystem::GetSpringBoneTuning() noexcept {
    return Impl->SpringTuning;
}

const SpringBoneTuningStore& AnimationSystem::GetSpringBoneTuning() const noexcept {
    return Impl->SpringTuning;
}

void AnimationSystem::SetViewerWorldPosition(const core::WorldPos64& ViewerPos) noexcept {
    if (Impl) {
        Impl->ViewerWorldPos = ViewerPos;
    }
}

void AnimationSystem::SetLodThrottleConfig(const AnimLodThrottleConfig& Config) noexcept {
    if (Impl) {
        Impl->ThrottleConfig = Config;
    }
}

void AnimationSystem::Step(
    world::World& TargetWorld,
    asset::AssetManager& Assets,
    core::JobSystem& Jobs,
    f32 DeltaSeconds,
    bool WaitForAssets
) {
    PLANA_PROFILE_SCOPE("AnimationSystem::Step");
    core::Timer StepTimer;

    Impl->PoseWorld = &TargetWorld;
    Impl->PoseAssets = &Assets;
    Impl->WorkItems.clear();
    Impl->RequiredPoseEntities.clear();
    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity,
                                                             const SkeletalMeshComponent& SkelMesh) {
        if (SkelMesh.Visible && SkelMesh.MasterPose.IsSet()) {
            const world::EntityId MasterEnt = TargetWorld.Resolve(SkelMesh.MasterPose);
            if (MasterEnt.IsValid() && MasterEnt != Entity) {
                Impl->RequiredPoseEntities.push_back(MasterEnt.Pack64());
            }
        }
    });
    TargetWorld.EachDeterministic<SocketAttachmentComponent>([&](world::EntityId AttachEnt,
                                                                 const SocketAttachmentComponent& SockComp) {
        if (!SockComp.Enabled || SockComp.SocketName.empty()) {
            return;
        }
        const world::EntityId HostEnt = TargetWorld.Resolve(SockComp.Target);
        if (HostEnt.IsValid() && HostEnt != AttachEnt) {
            Impl->RequiredPoseEntities.push_back(HostEnt.Pack64());
        }
    });
    std::ranges::sort(Impl->RequiredPoseEntities);
    u32 ThrottledCount = 0;

    // Every SkeletalMesh entity carries its animation state in an AnimRuntimeComponent. Add the missing ones
    // before any pointer into that pool is taken (the work items below hold them while the jobs run).
    std::vector<world::EntityId> MissingCarried;
    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity, const SkeletalMeshComponent&) {
        if (TargetWorld.TryGet<AnimRuntimeComponent>(Entity) == nullptr) {
            MissingCarried.push_back(Entity);
        }
    });
    for (const world::EntityId Entity : MissingCarried) {
        TargetWorld.AddOrReplace<AnimRuntimeComponent>(Entity, AnimRuntimeComponent{});
    }

    // SpringBone wind is a pure function of accumulated simulation time (no wall clock / RNG).
    if (std::isfinite(DeltaSeconds) && DeltaSeconds > 0.0f) {
        Impl->SpringSimTimeSeconds += static_cast<f64>(DeltaSeconds);
    }
    Impl->SpringTuningSnapshot = Impl->SpringTuning.GetParams();
    u32 SpringEntityCount = 0;
    u32 SpringJointCount = 0;
    const bool Advancing = std::isfinite(DeltaSeconds) && DeltaSeconds > 0.0f;

    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity, SkeletalMeshComponent& SkelMesh) {
        EntityAnimRuntimeState& State = Impl->RuntimeStates[Entity.Pack64()];
        auto* AnimComp = TargetWorld.TryGet<AnimatorComponent>(Entity);
        // External clock drive: consumed by every advancing step before any early out (the driver sets it again
        // before each tick), so a removed driver releases the Animator on the next tick. Zero-dt refreshes keep the
        // last tick's drive instead of falling back to the authored clip for one frame.
        bool ExternalDrive = false;
        if (AnimComp != nullptr) {
            if (Advancing) {
                ExternalDrive = std::exchange(AnimComp->ExternalDriveActive, false);
                AnimComp->ExternalDriveApplied = ExternalDrive;
            } else {
                ExternalDrive = AnimComp->ExternalDriveActive || AnimComp->ExternalDriveApplied;
            }
        }
        auto* const CarriedPtr = TargetWorld.TryGet<AnimRuntimeComponent>(Entity);
        if (CarriedPtr == nullptr) {
            return;
        }
        AnimRuntimeComponent& Run = *CarriedPtr;

        // Zero-Copy MasterPose follower entities reuse their master entity's evaluated pose when
        // skeletons are content-hash compatible!
        if (SkelMesh.MasterPose.IsSet()) {
            const world::EntityId MasterEnt = TargetWorld.Resolve(SkelMesh.MasterPose);
            if (MasterEnt.IsValid() && MasterEnt != Entity) {
                bool CompatibleMaster = true;
                if (!SkelMesh.SkeletonAssetPath.empty()) {
                    if (const auto* MasterSkelMesh = TargetWorld.TryGet<SkeletalMeshComponent>(MasterEnt);
                        MasterSkelMesh != nullptr && !MasterSkelMesh->SkeletonAssetPath.empty()) {
                        const std::string FollowerCooked = Assets.ResolveCookedPath(SkelMesh.SkeletonAssetPath);
                        const std::string MasterCooked = Assets.ResolveCookedPath(MasterSkelMesh->SkeletonAssetPath);
                        if (!FollowerCooked.empty() && !MasterCooked.empty() && FollowerCooked != MasterCooked) {
                            CompatibleMaster = false;
                        }
                    }
                }
                if (CompatibleMaster) {
                    State.MasterPoseEntity = MasterEnt;
                    return;
                }
            }
        }
        State.MasterPoseEntity = {};

        const bool RequiredByFollower = std::ranges::binary_search(Impl->RequiredPoseEntities, Entity.Pack64());
        if ((!SkelMesh.Visible && !RequiredByFollower) || SkelMesh.SkeletonAssetPath.empty()) {
            return;
        }

        if (State.CachedSkeletonPath != SkelMesh.SkeletonAssetPath || !State.SkeletonLease.IsValid() ||
            Assets.GetSkeletonState(State.SkeletonLease) == asset::AssetLoadState::Unloaded) {
            State.CachedSkeletonPath = SkelMesh.SkeletonAssetPath;
            State.SkeletonLease = Assets.AdoptLease(
                WaitForAssets ? Assets.LoadSkeletonSync(SkelMesh.SkeletonAssetPath)
                              : Assets.RequestSkeletonAsync(SkelMesh.SkeletonAssetPath)
            );
            State.Joints.Resolved = false;
            State.Avatar.reset();
        } else if (WaitForAssets && Assets.GetSkeletonState(State.SkeletonLease) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        if (!State.SkeletonLease.IsValid()) {
            return;
        }
        asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(State.SkeletonLease);
        if (!SkeletonPtr || SkeletonPtr->Joints.empty()) {
            return;
        }

        const std::string DesiredAvatarKey =
            SkelMesh.AvatarAssetPath.empty() ? SkelMesh.SkeletonAssetPath : SkelMesh.AvatarAssetPath;
        if (!State.Avatar || State.CachedAvatarPath != DesiredAvatarKey) {
            State.CachedAvatarPath = DesiredAvatarKey;
            State.Avatar = Assets.FindOrLoadAvatar(DesiredAvatarKey);
            State.Joints.Resolved = false;
        }
        if (!State.Joints.Resolved) {
            CacheHumanoidJointIndices(*SkeletonPtr, State.Avatar.get(), State.Joints);
            // The cached clip-start yaw was measured against the previous Hips joint / T-pose.
            State.RootYawBaseValid = false;
        }

        auto* TransComp = TargetWorld.TryGet<world::TransformComponent>(Entity);
        // An external drive evaluates on a copy, so the authored Animator fields stay as they are.
        if (ExternalDrive) {
            State.DrivenAnimator = *AnimComp;
            State.DrivenAnimator.Mode = AnimPlaybackMode::SingleClip;
            State.DrivenAnimator.ClipAssetPath = AnimComp->ExternalClipPath;
            State.DrivenAnimator.Looping = false;
            State.DrivenAnimator.Playing = false;
            State.DrivenAnimator.CurrentTimeSeconds = AnimComp->ExternalTimeSeconds;
            AnimComp = &State.DrivenAnimator;
        }

        // SpringBone secondary physics is opt-in per entity (SpringBoneComponent) and needs cooked
        // avatar spring data. Rig (re)builds allocate here on the main thread, never inside the jobs.
        const auto* SpringComp = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const bool SpringActive = SpringComp != nullptr && SpringComp->Enabled && Impl->SpringTuningSnapshot.Enabled &&
            State.Avatar != nullptr && !State.Avatar->SpringBones.IsEmpty();
        if (SpringActive) {
            if (!State.SpringRig.RigBuilt || State.SpringRigAvatar != State.Avatar ||
                State.SpringRigSkeleton != SkeletonPtr ||
                State.SpringRigMaxJoints != Impl->SpringTuningSnapshot.MaxJointsPerEntity) {
                BuildSpringBoneRig(
                    *SkeletonPtr,
                    State.Avatar->SpringBones,
                    Impl->SpringTuningSnapshot.MaxJointsPerEntity,
                    State.SpringRig
                );
                State.SpringRigAvatar = State.Avatar;
                State.SpringRigSkeleton = SkeletonPtr;
                State.SpringRigMaxJoints = Impl->SpringTuningSnapshot.MaxJointsPerEntity;
            }
            ++SpringEntityCount;
            // Sized on the main thread; a rebuilt rig with the same layout keeps the carried swing.
            PrepareSpringBoneSimulation(State.SpringRig, Run.SpringSim);
            SpringJointCount += static_cast<u32>(State.SpringRig.SimJoints.size());
        } else if (Run.SpringSim.SimInitialized) {
            // Disabled at runtime: forget the swing so re-enabling restarts from the animated pose.
            ResetSpringBoneSimulation(Run.SpringSim);
        }

        // Distant crowd animation update throttling (never throttles RootMotion or Ragdoll!).
        f32 EffectiveDt = DeltaSeconds;
        bool GraphExtractsRootMotion = false;
        if (AnimComp != nullptr && AnimComp->LocomotionState != LocomotionAnimState::Grounded) {
            if (const AnimGraphProfile* Prof = Impl->Graphs.FindProfile(AnimComp->AnimGraphProfile)) {
                const char* StateKey = (AnimComp->LocomotionState == LocomotionAnimState::CustomState &&
                                        !AnimComp->CustomStateName.empty())
                    ? AnimComp->CustomStateName.c_str()
                    : LocomotionAnimStateToKey(AnimComp->LocomotionState);
                if (const auto StIt = Prof->StateClips.find(StateKey); StIt != Prof->StateClips.end()) {
                    GraphExtractsRootMotion = StIt->second.ExtractRootMotion;
                }
            }
        }
        const bool CanThrottle = Impl->ThrottleConfig.Enabled && TransComp != nullptr &&
            !Run.ModelSpaceMatrices.empty() && !Run.RagdollDriven &&
            (AnimComp == nullptr ||
             (!AnimComp->EnableRootMotion && !GraphExtractsRootMotion &&
              AnimComp->LocomotionState != LocomotionAnimState::CustomState &&
              AnimComp->LocomotionState != LocomotionAnimState::Ragdoll));
        if (CanThrottle && DeltaSeconds > 0.0f) {
            const core::DVec3 ViewDelta = TransComp->Position.OffsetFrom(Impl->ViewerWorldPos);
            const f64 DistM = std::sqrt(glm::dot(ViewDelta, ViewDelta));
            u32 Stride = 1u;
            if (DistM >= static_cast<f64>(Impl->ThrottleConfig.QuarterRateDistanceM)) {
                Stride = 4u;
            } else if (DistM >= static_cast<f64>(Impl->ThrottleConfig.HalfRateDistanceM)) {
                Stride = 2u;
            }
            Run.AccumulatedThrottleDt += DeltaSeconds;
            if (Stride > 1u && ((static_cast<u64>(Entity.Index) + Impl->StepsExecuted) % Stride) != 0ULL) {
                ++ThrottledCount;
                return;
            }
            EffectiveDt = Run.AccumulatedThrottleDt;
            Run.AccumulatedThrottleDt = 0.0f;
        } else {
            Run.AccumulatedThrottleDt = 0.0f;
        }

        EvalWorkItem Item{};
        Item.Entity = Entity;
        Item.EffectiveDeltaSeconds = EffectiveDt;
        Item.SkelMesh = &SkelMesh;
        Item.Animator = AnimComp;
        Item.ExternalDrive = ExternalDrive;
        Item.FootComp = TargetWorld.TryGet<FootPlacementComponent>(Entity);
        Item.LookAtComp = TargetWorld.TryGet<LookAtIkComponent>(Entity);
        Item.HandComp = TargetWorld.TryGet<HandIkComponent>(Entity);
        Item.ExprComp = TargetWorld.TryGet<ExpressionComponent>(Entity);
        if (TransComp != nullptr) {
            Item.EntityWorldPos = TransComp->Position;
            Item.EntityWorldRot = TransComp->Rotation;
            Item.EntityWorldScale = TransComp->Scale;
        }
        Item.State = &State;
        Item.Carried = &Run;
        Item.Skeleton = SkeletonPtr;
        if (SpringActive && !State.SpringRig.SimJoints.empty()) {
            Item.SpringComp = SpringComp;
            Item.SpringTuning = &Impl->SpringTuningSnapshot;
            Item.TickDeltaSeconds = DeltaSeconds;
            Item.SpringSimTimeSeconds = Impl->SpringSimTimeSeconds;
        }

        if (AnimComp != nullptr) {
            Item.GraphProfile = Impl->Graphs.FindProfile(AnimComp->AnimGraphProfile);

            if (AnimComp->Mode == AnimPlaybackMode::SingleClip) {
                Item.SingleClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[0],
                    AnimComp->ClipAssetPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
            } else if (AnimComp->Mode == AnimPlaybackMode::AnimGraph && Item.GraphProfile != nullptr) {
                Item.GraphSamples2D.reserve(Item.GraphProfile->LocomotionSamples2D.size());
                for (const BlendSpaceSample2D& Sample : Item.GraphProfile->LocomotionSamples2D) {
                    ClipLeaseSlot& Slot = State.GraphClipLeases[Sample.ClipPath];
                    Item.GraphSamples2D.push_back(
                        EvalSampleInput{
                            .Ref = Impl->ResolveClipWithRetarget(
                                Assets,
                                Slot,
                                Sample.ClipPath,
                                *SkeletonPtr,
                                State.Avatar.get(),
                                WaitForAssets
                            ),
                            .VelocityLocal = Sample.VelocityLocal,
                            .PlaybackScale = Sample.PlaybackScale,
                        }
                    );
                }
                if (AnimComp->LocomotionState != LocomotionAnimState::Grounded) {
                    const char* StateKey = (AnimComp->LocomotionState == LocomotionAnimState::CustomState &&
                                            !AnimComp->CustomStateName.empty())
                        ? AnimComp->CustomStateName.c_str()
                        : LocomotionAnimStateToKey(AnimComp->LocomotionState);
                    if (const auto StIt = Item.GraphProfile->StateClips.find(StateKey);
                        StIt != Item.GraphProfile->StateClips.end()) {
                        ClipLeaseSlot& Slot = State.GraphClipLeases[StIt->second.ClipPath];
                        Item.ActiveStateClip = Impl->ResolveClipWithRetarget(
                            Assets,
                            Slot,
                            StIt->second.ClipPath,
                            *SkeletonPtr,
                            State.Avatar.get(),
                            WaitForAssets
                        );
                        Item.ActiveStateLooping = StIt->second.Looping;
                        Item.ActiveStateExtractsRootMotion = StIt->second.ExtractRootMotion;
                        Item.ActiveStateOnFinish = StIt->second.OnFinishState;
                    } else if (
                        AnimComp->LocomotionState == LocomotionAnimState::CustomState &&
                        !AnimComp->OverrideClipPath.empty()
                    ) {
                        Item.ActiveStateClip = Impl->ResolveClipWithRetarget(
                            Assets,
                            State.FixedClipLeases[5],
                            AnimComp->OverrideClipPath,
                            *SkeletonPtr,
                            State.Avatar.get(),
                            WaitForAssets
                        );
                        Item.ActiveStateLooping = true;
                        Item.ActiveStateExtractsRootMotion = false;
                    }
                }
            } else {
                Item.IdleClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[1],
                    AnimComp->IdleClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.WalkClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[2],
                    AnimComp->WalkClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.RunClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[3],
                    AnimComp->RunClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.JumpClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[4],
                    AnimComp->JumpClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.OverrideClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[5],
                    AnimComp->OverrideClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );

                if (Item.GraphProfile != nullptr && AnimComp->LocomotionState != LocomotionAnimState::Grounded &&
                    AnimComp->LocomotionState != LocomotionAnimState::Jumping) {
                    const char* StateKey = (AnimComp->LocomotionState == LocomotionAnimState::CustomState &&
                                            !AnimComp->CustomStateName.empty())
                        ? AnimComp->CustomStateName.c_str()
                        : LocomotionAnimStateToKey(AnimComp->LocomotionState);
                    if (const auto StIt = Item.GraphProfile->StateClips.find(StateKey);
                        StIt != Item.GraphProfile->StateClips.end()) {
                        ClipLeaseSlot& Slot = State.GraphClipLeases[StIt->second.ClipPath];
                        Item.ActiveStateClip = Impl->ResolveClipWithRetarget(
                            Assets,
                            Slot,
                            StIt->second.ClipPath,
                            *SkeletonPtr,
                            State.Avatar.get(),
                            WaitForAssets
                        );
                        Item.ActiveStateLooping = StIt->second.Looping;
                        Item.ActiveStateExtractsRootMotion = StIt->second.ExtractRootMotion;
                        Item.ActiveStateOnFinish = StIt->second.OnFinishState;
                        if (AnimComp->LocomotionState == LocomotionAnimState::CustomState && !Item.OverrideClip.Clip) {
                            Item.OverrideClip = Item.ActiveStateClip;
                        }
                    }
                }
            }

            // Resolve optional Upper-Body layer clip (from GraphProfile or direct clip path).
            if (!AnimComp->UpperBodyAction.empty() && AnimComp->UpperBodyWeight > 1e-3f) {
                std::string LayerClipPath;
                if (Item.GraphProfile != nullptr) {
                    if (const auto LayerIt = Item.GraphProfile->UpperBodyLayers.find(AnimComp->UpperBodyAction);
                        LayerIt != Item.GraphProfile->UpperBodyLayers.end()) {
                        LayerClipPath = LayerIt->second.ClipPath;
                        Item.UpperLayerAdditive = LayerIt->second.Additive;
                        Item.UpperLayerLooping = LayerIt->second.Looping;
                        Item.UpperSpineFeather = LayerIt->second.SpineFeatherWeight;
                        Item.UpperChestFeather = LayerIt->second.ChestFeatherWeight;
                    }
                }
                if (LayerClipPath.empty() && AnimComp->UpperBodyAction.find('/') != std::string::npos) {
                    LayerClipPath = AnimComp->UpperBodyAction;
                }
                if (!LayerClipPath.empty()) {
                    ClipLeaseSlot& Slot = State.GraphClipLeases[LayerClipPath];
                    Item.UpperLayerClip = Impl->ResolveClipWithRetarget(
                        Assets,
                        Slot,
                        LayerClipPath,
                        *SkeletonPtr,
                        State.Avatar.get(),
                        WaitForAssets
                    );
                }
            }
        }

        Impl->WorkItems.push_back(std::move(Item));
    });

    if (Impl->WorkItems.size() >= 4u && Jobs.IsInitialized()) {
        const core::JobHandle Batch =
            Jobs.ParallelFor(static_cast<u32>(Impl->WorkItems.size()), 2u, [&](u32 Begin, u32 End) {
                for (u32 Idx = Begin; Idx < End; ++Idx) {
                    EvaluateWorkItemOnWorker(Impl->WorkItems[Idx]);
                }
            });
        Jobs.Wait(Batch);
    } else {
        for (EvalWorkItem& Item : Impl->WorkItems) {
            EvaluateWorkItemOnWorker(Item);
        }
    }

    constexpr usize MaxQueuedNotifies = 2048u;
    u32 TotalJoints = 0;
    for (const EvalWorkItem& Item : Impl->WorkItems) {
        TotalJoints += static_cast<u32>(Item.State->SkinningMatrices.size());
        for (const AnimNotifyEvent& Evt : Item.State->LocalNotifies) {
            Impl->NotifyQueue.push_back(Evt);
        }
    }
    if (Impl->NotifyQueue.size() > MaxQueuedNotifies) {
        const usize Overflow = Impl->NotifyQueue.size() - MaxQueuedNotifies;
        Impl->NotifyQueue.erase(
            Impl->NotifyQueue.begin(),
            Impl->NotifyQueue.begin() + static_cast<std::ptrdiff_t>(Overflow)
        );
    }

    // Sync Bone Socket attachments (SocketAttachmentComponent -> TransformComponent) in EntityId
    // order.
    bool AnySocketSynced = false;
    TargetWorld.EachDeterministic<SocketAttachmentComponent, world::TransformComponent>(
        [&](world::EntityId AttachEntity,
            const SocketAttachmentComponent& SockComp,
            world::TransformComponent& AttachTrans) {
            if (!SockComp.Enabled || SockComp.SocketName.empty()) {
                return;
            }
            const world::EntityId HostEntity = TargetWorld.Resolve(SockComp.Target);
            if (!HostEntity.IsValid() || HostEntity == AttachEntity) {
                return;
            }

            const EntityAnimRuntimeState* HostState = Impl->FindResolvedState(HostEntity);
            const auto* HostTrans = TargetWorld.TryGet<world::TransformComponent>(HostEntity);
            const std::span<const core::Mat4> HostModelMats = FindModelSpaceMatrices(HostEntity);
            if (HostState == nullptr || HostTrans == nullptr || HostModelMats.empty()) {
                return;
            }

            i32 JointIdx = -1;
            core::Vec3 SockOffset = SockComp.LocalOffset;
            core::Quat SockRot = SockComp.LocalRotation;
            core::Vec3 SockScale = SockComp.LocalScale;

            if (HostState->Avatar != nullptr) {
                if (const asset::BoneSocketDesc* SockDesc = HostState->Avatar->FindSocket(SockComp.SocketName);
                    SockDesc != nullptr && SockDesc->JointIndex >= 0) {
                    JointIdx = SockDesc->JointIndex;
                    SockOffset = SockDesc->LocalOffset + (SockDesc->LocalRotation * SockComp.LocalOffset);
                    SockRot = glm::normalize(SockDesc->LocalRotation * SockComp.LocalRotation);
                    SockScale = SockDesc->LocalScale * SockComp.LocalScale;
                }
            }
            if (JointIdx < 0 && HostState->SkeletonLease.IsValid()) {
                if (const asset::SkeletonAssetPtr HostSkel = Assets.GetSkeleton(HostState->SkeletonLease)) {
                    JointIdx = HostSkel->FindJointIndexByName(SockComp.SocketName);
                }
            }
            if (JointIdx < 0 || std::cmp_greater_equal(JointIdx, HostModelMats.size())) {
                return;
            }

            const core::Mat4& JointModelMat = HostModelMats[static_cast<usize>(JointIdx)];
            const core::Mat4 LocalSockMat = glm::translate(core::Mat4{1.0f}, SockOffset) * glm::mat4_cast(SockRot) *
                glm::scale(core::Mat4{1.0f}, SockScale);
            const core::Mat4 CombinedModel = JointModelMat * LocalSockMat;

            const core::Vec3 ScaledOffset = HostTrans->Rotation * (core::Vec3{CombinedModel[3]} * HostTrans->Scale);
            AttachTrans.Position = HostTrans->Position.Translated(ScaledOffset);
            AttachTrans.Rotation = glm::normalize(HostTrans->Rotation * ExtractRotFromMatrix(CombinedModel));
            AttachTrans.Scale = SockScale * HostTrans->Scale;
            AnySocketSynced = true;
        }
    );

    if (AnySocketSynced) {
        TargetWorld.SyncTransforms();
    }

    Impl->LastEvaluatedEntities = static_cast<u32>(Impl->WorkItems.size());
    Impl->LastThrottledEntities = ThrottledCount;
    Impl->LastEvaluatedJoints = TotalJoints;
    Impl->LastSpringEntities = SpringEntityCount;
    Impl->LastSpringJoints = SpringJointCount;
    Impl->LastStepDurationMs = StepTimer.ElapsedMillis();
    // Only advancing steps move the throttle phase, so zero-dt refreshes (paused ticks, frames without a tick)
    // never change which entities a later tick evaluates.
    if (std::isfinite(DeltaSeconds) && DeltaSeconds > 0.0f) {
        ++Impl->StepsExecuted;
    }
}

void AnimationSystem::ApplyRagdollWorldPoses(
    world::World& TargetWorld,
    asset::AssetManager& Assets,
    world::EntityId Entity,
    std::span<const RagdollLimbWorldPose> LimbPoses,
    bool WaitForAssets
) {
    if (!Impl || !Entity.IsValid() || LimbPoses.empty()) {
        return;
    }
    auto* SkelMesh = TargetWorld.TryGet<SkeletalMeshComponent>(Entity);
    auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Entity);
    if (SkelMesh == nullptr || Trans == nullptr || SkelMesh->SkeletonAssetPath.empty()) {
        return;
    }

    Impl->PoseWorld = &TargetWorld;
    EntityAnimRuntimeState& State = Impl->RuntimeStates[Entity.Pack64()];
    if (TargetWorld.TryGet<AnimRuntimeComponent>(Entity) == nullptr) {
        TargetWorld.AddOrReplace<AnimRuntimeComponent>(Entity, AnimRuntimeComponent{});
    }
    AnimRuntimeComponent& Run = *TargetWorld.TryGet<AnimRuntimeComponent>(Entity);
    if (State.CachedSkeletonPath != SkelMesh->SkeletonAssetPath || !State.SkeletonLease.IsValid()) {
        State.CachedSkeletonPath = SkelMesh->SkeletonAssetPath;
        State.SkeletonLease = Assets.AdoptLease(
            WaitForAssets ? Assets.LoadSkeletonSync(SkelMesh->SkeletonAssetPath)
                          : Assets.RequestSkeletonAsync(SkelMesh->SkeletonAssetPath)
        );
    }
    if (!State.SkeletonLease.IsValid()) {
        return;
    }
    const asset::SkeletonAssetPtr SkelPtr = Assets.GetSkeleton(State.SkeletonLease);
    if (!SkelPtr || SkelPtr->Joints.empty()) {
        return;
    }

    const usize JointCount = SkelPtr->Joints.size();
    if (Run.LocalPoses.size() != JointCount) {
        InitializeBindPose(*SkelPtr, Run.LocalPoses);
    }
    Run.ModelSpaceMatrices.resize(JointCount, core::Mat4{1.0f});
    State.SkinningMatrices.resize(JointCount, core::Mat4{1.0f});

    // Map WorldPos64 ragdoll limb poses into character model space relative to Trans.
    const core::Quat InvEntityRot = glm::inverse(Trans->Rotation);
    const core::Vec3 InvScale{
        (std::abs(Trans->Scale.x) > 1e-4f) ? (1.0f / Trans->Scale.x) : 1.0f,
        (std::abs(Trans->Scale.y) > 1e-4f) ? (1.0f / Trans->Scale.y) : 1.0f,
        (std::abs(Trans->Scale.z) > 1e-4f) ? (1.0f / Trans->Scale.z) : 1.0f,
    };

    std::vector<u8> HasRagdollOverride(JointCount, 0u);
    std::vector<core::Mat4> OverrideModelMats(JointCount, core::Mat4{1.0f});
    for (const RagdollLimbWorldPose& Limb : LimbPoses) {
        if (Limb.JointIndex < 0 || std::cmp_greater_equal(Limb.JointIndex, JointCount)) {
            continue;
        }
        const auto JIdx = static_cast<usize>(Limb.JointIndex);
        const core::DVec3 RelWorldD = Limb.WorldPosition.OffsetFrom(Trans->Position);
        const core::Vec3 RelWorldF{
            static_cast<f32>(RelWorldD.x),
            static_cast<f32>(RelWorldD.y),
            static_cast<f32>(RelWorldD.z)
        };
        const core::Vec3 ModelPos = (InvEntityRot * RelWorldF) * InvScale;
        const core::Quat ModelRot = glm::normalize(InvEntityRot * Limb.WorldRotation);

        HasRagdollOverride[JIdx] = 1u;
        OverrideModelMats[JIdx] = glm::translate(core::Mat4{1.0f}, ModelPos) * glm::mat4_cast(ModelRot) *
            glm::scale(core::Mat4{1.0f}, SkelPtr->Joints[JIdx].BindScale);
    }

    // Propagate parent-to-child so both overridden ragdoll bones AND non-ragdoll child bones
    // (fingers, jaw, twist bones) update their LocalPoses, ModelSpaceMatrices, and
    // SkinningMatrices!
    std::vector<u8> Visited(JointCount, 0u);
    auto EvalRagdollJoint = [&](auto&& Self, usize JIdx) -> void {
        if (Visited[JIdx] == 2u) {
            return;
        }
        if (Visited[JIdx] == 1u) {
            Visited[JIdx] = 2u;
            return;
        }
        Visited[JIdx] = 1u;
        const i32 PIdx = SkelPtr->Joints[JIdx].ParentIndex;
        core::Mat4 ParentModel{1.0f};
        if (PIdx >= 0 && std::cmp_less(PIdx, JointCount)) {
            Self(Self, static_cast<usize>(PIdx));
            ParentModel = Run.ModelSpaceMatrices[static_cast<usize>(PIdx)];
        }
        if (HasRagdollOverride[JIdx] != 0u) {
            Run.ModelSpaceMatrices[JIdx] = OverrideModelMats[JIdx];
            const core::Mat4 LocalMat = glm::inverse(ParentModel) * OverrideModelMats[JIdx];
            Run.LocalPoses[JIdx].Translation = core::Vec3{LocalMat[3]};
            Run.LocalPoses[JIdx].Rotation = ExtractRotFromMatrix(LocalMat);
        } else {
            Run.ModelSpaceMatrices[JIdx] = ParentModel * Run.LocalPoses[JIdx].ToMatrix();
        }
        State.SkinningMatrices[JIdx] = Run.ModelSpaceMatrices[JIdx] * SkelPtr->Joints[JIdx].InverseBindMatrix;
        Visited[JIdx] = 2u;
    };

    for (usize JIdx = 0; JIdx < JointCount; ++JIdx) {
        EvalRagdollJoint(EvalRagdollJoint, JIdx);
    }

    Run.RagdollDriven = true;
    Run.ActiveState = LocomotionAnimState::Ragdoll;
    Run.StateInitialized = true;
    if (auto* AnimComp = TargetWorld.TryGet<AnimatorComponent>(Entity)) {
        AnimComp->LocomotionState = LocomotionAnimState::Ragdoll;
    }
}

std::span<const core::Mat4> AnimationSystem::FindSkinningPalette(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return {};
    }
    const EntityAnimRuntimeState* State = Impl->FindResolvedState(Entity);
    return (State != nullptr) ? std::span<const core::Mat4>(State->SkinningMatrices) : std::span<const core::Mat4>{};
}

std::span<const core::Mat4> AnimationSystem::FindModelSpaceMatrices(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return {};
    }
    if (Impl->PoseWorld == nullptr || !Entity.IsValid() || !Impl->PoseWorld->IsAlive(Entity)) {
        return {};
    }
    world::World& PoseWorld = *Impl->PoseWorld;
    // Followers read their master's pose. The cached link is used when present; after ResetCaches() the
    // SkeletalMesh master reference resolves it, so callers before the next Step still see the carried pose.
    world::EntityId Owner = Entity;
    if (const auto Found = Impl->RuntimeStates.find(Entity.Pack64()); Found != Impl->RuntimeStates.end()) {
        if (Found->second.MasterPoseEntity.IsValid()) {
            Owner = Found->second.MasterPoseEntity;
        }
    } else if (
        const auto* SkelMesh = PoseWorld.TryGet<SkeletalMeshComponent>(Entity);
        SkelMesh != nullptr && SkelMesh->MasterPose.IsSet()
    ) {
        if (const world::EntityId MasterEnt = PoseWorld.Resolve(SkelMesh->MasterPose); MasterEnt.IsValid()) {
            Owner = MasterEnt;
        }
    }
    const auto* Run = PoseWorld.TryGet<AnimRuntimeComponent>(Owner);
    return (Run != nullptr) ? std::span<const core::Mat4>(Run->ModelSpaceMatrices) : std::span<const core::Mat4>{};
}

const asset::HumanoidAvatarData* AnimationSystem::FindEntityAvatar(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return nullptr;
    }
    if (const EntityAnimRuntimeState* State = Impl->FindResolvedState(Entity); State != nullptr) {
        return State->Avatar ? State->Avatar.get() : nullptr;
    }
    // No cached entry (after ResetCaches(), before the next Step): resolve from the SkeletalMesh so runtime systems
    // that run before anim.step see the same avatar. The AssetManager avatar cache owns the returned data.
    if (Impl->PoseWorld == nullptr || Impl->PoseAssets == nullptr || !Entity.IsValid() ||
        !Impl->PoseWorld->IsAlive(Entity)) {
        return nullptr;
    }
    world::World& PoseWorld = *Impl->PoseWorld;
    world::EntityId Owner = Entity;
    if (const auto* SkelMesh = PoseWorld.TryGet<SkeletalMeshComponent>(Entity);
        SkelMesh != nullptr && SkelMesh->MasterPose.IsSet()) {
        if (const world::EntityId MasterEnt = PoseWorld.Resolve(SkelMesh->MasterPose); MasterEnt.IsValid()) {
            Owner = MasterEnt;
        }
    }
    const auto* OwnerMesh = PoseWorld.TryGet<SkeletalMeshComponent>(Owner);
    if (OwnerMesh == nullptr || OwnerMesh->SkeletonAssetPath.empty()) {
        return nullptr;
    }
    const std::string& Key =
        OwnerMesh->AvatarAssetPath.empty() ? OwnerMesh->SkeletonAssetPath : OwnerMesh->AvatarAssetPath;
    return Impl->PoseAssets->FindOrLoadAvatar(Key).get();
}

std::span<const ActiveMorphWeightEntry> AnimationSystem::FindActiveMorphWeights(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return {};
    }
    const EntityAnimRuntimeState* State = Impl->FindResolvedState(Entity);
    return (State != nullptr) ? std::span<const ActiveMorphWeightEntry>(State->ActiveMorphWeights)
                              : std::span<const ActiveMorphWeightEntry>{};
}

std::span<const ActiveMorphWeightEntry> AnimationSystem::FindPrevMorphWeights(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return {};
    }
    const EntityAnimRuntimeState* State = Impl->FindResolvedState(Entity);
    return (State != nullptr) ? std::span<const ActiveMorphWeightEntry>(State->PrevMorphWeights)
                              : std::span<const ActiveMorphWeightEntry>{};
}

RootMotionDelta AnimationSystem::ConsumeRootMotionDelta(world::World& TargetWorld, world::EntityId Entity) noexcept {
    auto* Run = TargetWorld.TryGet<AnimRuntimeComponent>(Entity);
    if (Run == nullptr) {
        return {};
    }
    const RootMotionDelta Copy = Run->PendingRootMotion;
    Run->PendingRootMotion = RootMotionDelta{};
    return Copy;
}

void AnimationSystem::DrainNotifyEvents(std::vector<AnimNotifyEvent>& OutEvents) {
    OutEvents.clear();
    if (!Impl) {
        return;
    }
    OutEvents.swap(Impl->NotifyQueue);
}

nlohmann::json AnimationSystem::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::anim::AnimationSystem"},
        {"steps_executed", Impl ? Impl->StepsExecuted : 0ULL},
        {"tracked_entities", Impl ? Impl->RuntimeStates.size() : 0ULL},
        {"cached_retarget_pairs", Impl ? Impl->RigPairs.size() : 0ULL},
        {"last_evaluated_entities", Impl ? Impl->LastEvaluatedEntities : 0u},
        {"last_throttled_entities", Impl ? Impl->LastThrottledEntities : 0u},
        {"last_evaluated_joints", Impl ? Impl->LastEvaluatedJoints : 0u},
        {"pending_notifies", Impl ? Impl->NotifyQueue.size() : 0ULL},
        {"last_step_ms", Impl ? Impl->LastStepDurationMs : 0.0},
        {"spring_bones",
         {
             {"enabled", Impl ? Impl->SpringTuning.GetParams().Enabled : false},
             {"tuning_revision", Impl ? Impl->SpringTuning.GetRevision() : 0ULL},
             {"last_simulated_entities", Impl ? Impl->LastSpringEntities : 0u},
             {"last_simulated_joints", Impl ? Impl->LastSpringJoints : 0u},
             {"sim_time_seconds", Impl ? Impl->SpringSimTimeSeconds : 0.0},
         }},
    };
}

nlohmann::json AnimationSystem::InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const {
    if (!Impl || !TargetWorld.IsAlive(Entity)) {
        return nlohmann::json{
            {"subsystem", "plana::anim::AnimationSystem"},
            {"alive", false},
        };
    }

    const EntityAnimRuntimeState* DirectState = nullptr;
    if (const auto It = Impl->RuntimeStates.find(Entity.Pack64()); It != Impl->RuntimeStates.end()) {
        DirectState = &It->second;
    }
    const EntityAnimRuntimeState* EffectiveState = Impl->FindResolvedState(Entity);
    // Master-pose followers report the master's carried state, like their evaluated pose.
    const world::EntityId StateEntity =
        (DirectState != nullptr && DirectState->MasterPoseEntity.IsValid() && EffectiveState != DirectState)
        ? DirectState->MasterPoseEntity
        : Entity;
    const auto* Run = TargetWorld.TryGet<AnimRuntimeComponent>(StateEntity);

    const auto ReadEntName = [&](world::EntityId Id) -> std::string {
        const auto* NameComp = TargetWorld.TryGet<world::NameComponent>(Id);
        return (NameComp != nullptr) ? NameComp->Name : std::string{};
    };

    nlohmann::json Out{
        {"subsystem", "plana::anim::AnimationSystem"},
        {"uuid", TargetWorld.GetUuid(Entity).ToString()},
        {"name", ReadEntName(Entity)},
        {"has_runtime_state", EffectiveState != nullptr},
    };

    if (DirectState != nullptr && DirectState->MasterPoseEntity.IsValid()) {
        Out["master_pose_uuid"] = TargetWorld.GetUuid(DirectState->MasterPoseEntity).ToString();
        Out["master_pose_name"] = ReadEntName(DirectState->MasterPoseEntity);
    }

    const auto* AnimComp = TargetWorld.TryGet<AnimatorComponent>(Entity);
    const auto* FootComp = TargetWorld.TryGet<FootPlacementComponent>(Entity);
    const auto* LookAtComp = TargetWorld.TryGet<LookAtIkComponent>(Entity);
    const auto* HandComp = TargetWorld.TryGet<HandIkComponent>(Entity);

    if (EffectiveState != nullptr && Run != nullptr) {
        const f32 BlendDur = (AnimComp != nullptr) ? std::max(0.0f, AnimComp->StateBlendDuration) : 0.0f;
        const f32 TransProgress =
            (BlendDur > 1e-4f) ? std::clamp(Run->StateTransitionElapsed / BlendDur, 0.0f, 1.0f) : 1.0f;

        Out["active_state"] = LocomotionAnimStateToKey(Run->ActiveState);
        Out["active_custom_state"] = Run->ActiveCustomStateName;
        Out["active_clip"] = EffectiveState->LastActiveClipPath;
        Out["ragdoll_driven"] = Run->RagdollDriven;
        Out["state_local_time_sec"] = Run->StateLocalTimeSeconds;
        Out["transition_elapsed_sec"] = Run->StateTransitionElapsed;
        Out["transition_progress"] = TransProgress;
        Out["skeleton_path"] = EffectiveState->CachedSkeletonPath;
        Out["avatar_path"] = EffectiveState->CachedAvatarPath;
        Out["evaluated_joint_count"] = EffectiveState->SkinningMatrices.size();
        Out["mmd_rig"] = {
            {"ik_chains_solved", EffectiveState->MmdStats.IkChainsSolved},
            {"ik_chains_disabled", EffectiveState->MmdStats.IkChainsDisabled},
            {"appends_applied", EffectiveState->MmdStats.AppendsApplied},
            {"max_ik_error_m", EffectiveState->MmdStats.MaxIkErrorM},
        };

        nlohmann::json BlendArr = nlohmann::json::array();
        const usize BlendCount =
            std::min(EffectiveState->LastBlendWeights2D.size(), EffectiveState->LastBlendClips2D.size());
        for (usize Idx = 0; Idx < BlendCount; ++Idx) {
            BlendArr.push_back({
                {"clip", EffectiveState->LastBlendClips2D[Idx]},
                {"weight", EffectiveState->LastBlendWeights2D[Idx]},
            });
        }
        Out["blend_space_2d"] = std::move(BlendArr);

        if (EffectiveState->Avatar) {
            nlohmann::json MappedBones = nlohmann::json::object();
            for (usize BIdx = 0; BIdx < EffectiveState->Avatar->Bones.size(); ++BIdx) {
                const asset::HumanoidBoneMapping& Mapping = EffectiveState->Avatar->Bones[BIdx];
                if (Mapping.JointIndex >= 0) {
                    MappedBones[asset::HumanoidBoneIdToVrmName(static_cast<asset::HumanoidBoneId>(BIdx))] = {
                        {"joint_index", Mapping.JointIndex},
                        {"joint_name", Mapping.JointName},
                    };
                }
            }
            Out["avatar"] = {
                {"mapped_bone_count", EffectiveState->Avatar->MappedBoneCount()},
                {"reference_hips_height_m", EffectiveState->Avatar->ReferenceHipsHeightM},
                {"total_height_m", EffectiveState->Avatar->TotalHeightM},
                {"bones", std::move(MappedBones)},
            };
        }

        nlohmann::json RetargetArr = nlohmann::json::array();
        for (const auto& [ClipKey, Slot] : EffectiveState->GraphClipLeases) {
            if (Slot.CachedRigPair) {
                RetargetArr.push_back({
                    {"clip", ClipKey},
                    {"source_skeleton", Slot.SourceSkeletonPath},
                    {"hips_height_scale", Slot.CachedRigPair->HipsHeightScale},
                    {"identity_pass_through", Slot.CachedRigPair->IsIdentityPassThrough},
                });
            }
        }
        Out["retarget_bindings"] = std::move(RetargetArr);

        nlohmann::json MorphArr = nlohmann::json::array();
        for (const ActiveMorphWeightEntry& Morph : EffectiveState->ActiveMorphWeights) {
            MorphArr.push_back({
                {"mesh", Morph.MeshLogicalPath},
                {"name", Morph.MorphTargetName},
                {"index", Morph.MorphTargetIndex},
                {"weight", Morph.Weight},
            });
        }
        Out["active_morphs"] = std::move(MorphArr);

        const auto* SpringComp = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const SpringBoneRig& SpringRig = EffectiveState->SpringRig;
        const SpringBoneSimState& SpringSim = Run->SpringSim;
        const bool AvatarHasSprings =
            EffectiveState->Avatar != nullptr && !EffectiveState->Avatar->SpringBones.IsEmpty();
        Out["spring_bones"] = {
            {"has_component", SpringComp != nullptr},
            {"enabled",
             SpringComp != nullptr && SpringComp->Enabled && Impl->SpringTuning.GetParams().Enabled &&
                 AvatarHasSprings},
            {"avatar_spring_count", AvatarHasSprings ? EffectiveState->Avatar->SpringBones.Springs.size() : 0ULL},
            {"avatar_joint_count", AvatarHasSprings ? EffectiveState->Avatar->SpringBones.TotalJointCount() : 0u},
            {"chain_count", SpringRig.ChainCount},
            {"joint_count", SpringRig.SimJoints.size()},
            {"collider_count", SpringRig.Colliders.size()},
            {"simulating", SpringSim.SimInitialized},
            {"last_substeps", SpringSim.LastSubsteps},
            {"reset_count", SpringSim.ResetCount},
            {"last_penetrations", SpringSim.LastPenetrations},
            {"last_angle_clamps", SpringSim.LastAngleClamps},
            {"last_max_angular_speed_rad_per_s", SpringSim.LastMaxAngularSpeedRadPerSec},
            {"tuning_revision", Impl->SpringTuning.GetRevision()},
        };
    }

    if (AnimComp != nullptr) {
        Out["upper_body_layer"] = {
            {"action", AnimComp->UpperBodyAction},
            {"weight", AnimComp->UpperBodyWeight},
            {"time_sec", AnimComp->UpperBodyTimeSeconds},
        };
    }

    const bool FootActive = FootComp != nullptr && FootComp->Enabled && FootComp->Active;
    Out["ik_state"] = {
        {"foot_placement_active", FootActive},
        {"foot_ik_weight", FootActive ? FootComp->Weight : 0.0f},
        {"pelvis_height_offset_m", (FootComp != nullptr) ? FootComp->PelvisHeightOffsetM : 0.0f},
        {"look_at_enabled", LookAtComp != nullptr && LookAtComp->Enabled},
        {"look_at_weight", (LookAtComp != nullptr) ? LookAtComp->Weight : 0.0f},
        {"hand_ik_enabled", HandComp != nullptr && HandComp->Enabled},
        {"hand_ik_weight", (HandComp != nullptr) ? HandComp->Weight : 0.0f},
    };

    return Out;
}

}  // namespace plana::anim
