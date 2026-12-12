#pragma once

#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::anim {

// True when Index names one of Count joints (-1 is the "no joint / no parent" value).
[[nodiscard]] constexpr bool IsValidJointIndex(i32 Index, usize Count) noexcept {
    return Index >= 0 && std::cmp_less(Index, Count);
}

struct JointLocalTransform {
    core::Vec3 Translation{0.0f, 0.0f, 0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] core::Mat4 ToMatrix() const noexcept {
        return glm::translate(core::Mat4{1.0f}, Translation) * glm::mat4_cast(Rotation) *
            glm::scale(core::Mat4{1.0f}, Scale);
    }
};

struct TwoBoneIkTarget {
    bool Enabled = false;
    i32 RootJointIndex = -1;
    i32 MidJointIndex = -1;
    i32 EndJointIndex = -1;
    core::Vec3 TargetModelPosition{0.0f, 0.0f, 0.0f};
    core::Vec3 PoleVectorModelDirection = core::Axis::Forward;
    f32 Weight = 1.0f;

    // Optional end-joint orientation alignment (e.g. ankle ground normal pitch/roll or hand grip).
    bool AlignEndNormal = false;
    core::Vec3 TargetEndModelNormal{0.0f, 1.0f, 0.0f};
    f32 MaxEndTiltRad = 0.610865f;  // 35 deg

    bool OverrideEndModelRotation = false;
    core::Quat TargetEndModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 EndRotationWeight = 0.0f;
};

struct LookAtIkTarget {
    bool Enabled = false;
    i32 UpperChestJointIndex = -1;
    i32 NeckJointIndex = -1;
    i32 HeadJointIndex = -1;
    i32 LeftEyeJointIndex = -1;
    i32 RightEyeJointIndex = -1;
    core::Vec3 TargetModelPosition{0.0f, 1.6f, -2.0f};
    f32 Weight = 1.0f;
    f32 MaxYawRad = 1.308997f;  // 75 deg
    f32 MaxPitchRad = 0.872665f;  // 50 deg
    bool HasHeadTPoseModelRotation = false;
    core::Quat HeadTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct EvaluatedSkeletonPose {
    std::vector<JointLocalTransform> LocalPoses;
    std::vector<core::Mat4> ModelSpaceMatrices;
    std::vector<core::Mat4> SkinningMatrices;
};

struct ActiveMorphWeightEntry {
    std::string MeshLogicalPath;
    std::string MorphTargetName;
    i32 MorphTargetIndex = -1;
    f32 Weight = 0.0f;
};

struct RootMotionDelta {
    bool Active = false;
    core::Vec3 LocalTranslationDelta{0.0f, 0.0f, 0.0f};
    f32 YawDeltaRad = 0.0f;
    // How far the pose itself turned (a motion matching clip's own root turn), apart from Active root motion: a
    // character whose facing follows the animation (CharacterTuningParams::TurnFollowsAnimationBlend) turns by it.
    bool TurnActive = false;
    f32 TurnYawDeltaRad = 0.0f;
};

// A clip notify that fired this tick (a footstep), written by anim.finish as a World message
// (plana/world/Message.h); game systems read them with Reads<AnimationNotifyMessage> and WorldRef.ReadMessages.
struct AnimationNotifyMessage {
    using IsMessage = std::true_type;

    // The animated entity whose clip fired it; anim.finish sets it when it writes the message.
    world::EntityRef Source{};
    std::string EventName;
    f32 NormalizedPhase = 0.0f;
    f32 LocomotionSpeedMps = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RagdollLimbWorldPose {
    i32 JointIndex = -1;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat WorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// Reusable per-worker scratch buffers eliminating steady-state heap allocations in Step().
struct AnimationWorkerScratch {
    std::vector<JointLocalTransform> PoseA;
    std::vector<JointLocalTransform> PoseB;
    std::vector<JointLocalTransform> PoseC;
    std::vector<JointLocalTransform> PoseD;
    // A transition decided while sampling the pose (EvaluationWorkItem::PendingClipTransition): the pose last shown and
    // where it was one tick before, and the destination clip's own pose one tick back from now and now.
    std::vector<JointLocalTransform> TransitionSource;
    std::vector<JointLocalTransform> TransitionSourcePrevious;
    std::vector<JointLocalTransform> TransitionClipPrevious;
    std::vector<JointLocalTransform> TransitionClipNow;
    std::vector<JointLocalTransform> SourceLocalPose;
    std::vector<core::Mat4> SourceModelMatrices;
    std::vector<core::Quat> TargetModelRotations;
    std::vector<core::Vec3> TargetModelScales;
    std::vector<f32> BoneMask;
    std::vector<f32> BlendWeights;
    std::vector<u8> VisitState;
    // Motion matching search: source clips not eligible this search (MotionGaitQuery::ExcludedSources).
    std::vector<u8> ExcludedMotionSources;
    // Set by SampleClipRetargeted each time it retargets a clip from another skeleton. A retargeted pose writes only
    // the humanoid bones and leaves an MMD rig's IK goal bones at bind, so the pose evaluation clears this before
    // sampling an entity's pose and keeps that pose's MMD IK chains off when it was set.
    bool SampledRetargetedClip = false;
};

}  // namespace plana::anim
