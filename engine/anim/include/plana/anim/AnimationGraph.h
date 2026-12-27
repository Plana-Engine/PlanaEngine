#pragma once

#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/MotionMatching.h"
#include "plana/anim/TurnAround.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/JsonFileLibrary.h"

namespace plana::anim {

struct BlendSpaceSample2D {
    core::AnimationClipPath ClipPath;
    core::Vec2 VelocityLocal{0.0f, 0.0f};
    f32 PlaybackScale = 1.0f;
};

enum class AnimationNotifyFoot : u8 {
    None = 0,
    Left = 1,
    Right = 2,
};

struct AnimationNotifyTriggerDescription {
    core::StringId EventName;
    f32 NormalizedPhase = 0.0f;
    f32 MinSpeedMps = 0.25f;
    AnimationNotifyFoot Foot = AnimationNotifyFoot::None;
};

struct AnimationStateClipDescription {
    core::AnimationClipPath ClipPath;
    bool Looping = false;
    bool ExtractRootMotion = false;
    core::StringId OnFinishState;
    f32 EnterHalfLifeSec = 0.0f;
    std::vector<core::AnimationClipPath> MovingClips;
    f32 MovingSpeedMps = 1.0f;
    f32 FallStartSec = 0.0f;
    core::AnimationClipPath AirClipPath;
    std::vector<core::AnimationClipPath> MovingAirClips;
    f32 AirStartSec = 0.0f;
    f32 AirBlendSec = 0.1f;
    f32 AirRiseSpeedMps = 5.0f;
    f32 AirFallSpeedMps = 6.0f;
    core::AnimationClipPath LandClipPath;
    std::vector<core::AnimationClipPath> MovingLandClips;
    f32 LandContactSec = 0.0f;
    f32 LandBlendOutSec = 0.2f;
};

struct AnimationUpperLayerDescription {
    core::StringId Name;
    core::AnimationClipPath ClipPath;
    bool Additive = false;
    bool Looping = true;
    f32 SpineFeatherWeight = 0.45f;
    f32 ChestFeatherWeight = 0.85f;
};

struct MotionMatchingDescription {
    std::vector<std::string> Clips;
    std::vector<MotionPlaybackVariant> Variants;
    f32 SearchIntervalSec = 0.1f;
    f32 MinCostImprovement = 0.25f;
    f32 UpperBodyPoseJumpHalfLifeSec = 0.0f;
    f32 VelocityHalfLifeSec = 0.25f;
    f32 TurnHalfLifeSec = 0.3f;
    f32 AccelerationLookaheadSec = 0.3f;
    bool PredictFromIntent = false;
    f32 RootFollowHalfLifeSec = 0.0f;
    f32 RootYawFollowHalfLifeSec = 0.0f;
    f32 MaxRootOffsetM = 0.3f;
    f32 MaxRootYawOffsetDeg = 45.0f;
    f32 TorsoLeadRatio = 0.0f;
    f32 MaxTorsoLeadDeg = 45.0f;
    f32 RootPullRatio = 0.0f;
    f32 IdlePullSpeedMps = 0.1f;
    f32 IdleYawPullDegPerSec = 20.0f;
    f32 RunSpeedMps = 2.2f;
    f32 GaitMismatchCost = 0.0f;
    bool GaitFromSpeed = false;
    bool GaitFlightAlsoRuns = false;
    f32 MinRemainingSec = 0.0f;
    f32 ActivityMismatchCost = 0.0f;
    // One cost for each of Clips, or empty.
    std::vector<f32> ClipCosts;
    MotionArrivalRules Arrival{};
    bool ClipMovesCapsule = false;
    f32 SteerDegPerSec = 90.0f;
    f32 MinSteerSec = 0.6f;
    f32 MaxSpeedChangeRatio = 0.12f;
    // Holds the share of its own turn that a standing turn clip may add to reach the asked facing.
    f32 StandingSteerRatio = 0.5f;
    // One flag for each of Clips, or empty. An aim clip plays only while the character is asked to face a yaw.
    std::vector<u8> AimClips;
    std::vector<std::string> TurnClips;
    f32 TurnClipMinDeg = 90.0f;
    bool SteadyGaitBlend = false;
    f32 SteadyGaitHoldSec = 0.3f;
    f32 SteadyGaitMaxTurnDeg = 20.0f;
    f32 SteadyGaitMaxRootOffsetM = 0.15f;
    MotionFeatureWeights Weights{};
    MotionActivityRules Activities{};
    f32 RestingTravelM = 0.5f;
    f32 FootstepMarginM = 0.01f;

    [[nodiscard]] bool IsEnabled() const noexcept {
        return !Clips.empty();
    }
};

struct AnimationGraph {
    std::vector<BlendSpaceSample2D> LocomotionSamples2D;
    f32 BlendWeightHalfLifeSec = 0.06f;
    core::Degrees FirstStepTurnDeg{20.0f};
    std::vector<AnimationNotifyTriggerDescription> LocomotionNotifies;
    std::unordered_map<core::StringId, AnimationStateClipDescription, core::StringIdHasher> StateClips;
    std::unordered_map<core::StringId, AnimationUpperLayerDescription, core::StringIdHasher> UpperBodyLayers;
    MotionMatchingDescription MotionMatching;
    TurnAroundDescription TurnAround;
};

[[nodiscard]] core::Result<AnimationGraph> ParseAnimationGraph(const core::Json& Root);

struct AnimationGraphFormat {
    using Document = AnimationGraph;
    static constexpr std::string_view Name = "Animation graph";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Graph, core::Json& Out);
};

using AnimationGraphLibrary = platform::JsonFileLibrary<AnimationGraphFormat>;

void EvaluateBlendSpace2DWeights(
    std::span<const BlendSpaceSample2D> Samples,
    const core::Vec2& QueryVelocityLocal,
    std::vector<f32>& OutWeights
);

void BuildUpperBodyBoneMask(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData* OptionalAvatar,
    f32 SpineFeather,
    f32 ChestFeather,
    std::vector<f32>& OutMask
);

void ApplyUpperBodyLayerBlend(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LayerPose,
    std::span<const f32> BoneMask,
    f32 LayerWeight,
    bool Additive,
    std::vector<JointLocalTransform>& InOutBasePose,
    std::span<const JointLocalTransform> OptionalAdditiveRefPose = {}
);

}  // namespace plana::anim
