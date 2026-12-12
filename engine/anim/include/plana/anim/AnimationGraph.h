#pragma once

#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/MotionMatching.h"
#include "plana/anim/TurnAround.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/JsonFileLibrary.h"

namespace plana::anim {

struct BlendSpaceSample2D {
    std::string ClipPath;
    core::Vec2 VelocityLocal{0.0f, 0.0f};  // [x, z] in the character frame (forward is -Z, core::Axis)
    f32 PlaybackScale = 1.0f;
};

// Which foot a footstep notify belongs to. Motion matching has no cycle phase, so it fires the notifies of a foot when
// that foot touches down; the blend space fires every notify at its phase.
enum class AnimationNotifyFoot : u8 {
    None = 0,
    Left = 1,
    Right = 2,
};

struct AnimationNotifyTriggerDescription {
    std::string EventName;
    f32 NormalizedPhase = 0.0f;
    f32 MinSpeedMps = 0.25f;
    AnimationNotifyFoot Foot = AnimationNotifyFoot::None;
};

struct AnimationStateClipDescription {
    std::string ClipPath;
    bool Looping = false;
    bool ExtractRootMotion = false;
    // The graph state a one-shot action (AnimationActionRequest) goes on to when this clip ends. Empty = the action
    // ends: the character goes back to what its posture and the Animator's player ask for.
    std::string OnFinishState;
    // Half-life of the blend into this state (0 = Animator.TransitionHalfLifeSec): a short one shows the first frames
    // of the clip (the push-off crouch of a jump) instead of fading them away.
    f32 EnterHalfLifeSec = 0.0f;
    // Played instead of ClipPath when the state starts at MovingSpeedMps or faster: the one whose first pose is
    // closest to the feet shown (so a jump leaves from the foot on the ground). Empty = ClipPath at every speed.
    std::vector<std::string> MovingClips;
    f32 MovingSpeedMps = 1.0f;
    // Where the clips start when the character is already falling (walked off a ledge) instead of taking off.
    f32 FallStartSec = 0.0f;
    // Air pose: from AirStartSec in the state the pose blends (over AirBlendSec) into AirClipPath sampled by the
    // character's vertical speed, not by time: rising at AirRiseSpeedMps or faster shows its first frame, falling at
    // AirFallSpeedMps or faster its last. Any jump height then shows the same rise, apex and fall. Empty = the state
    // clip plays on. MovingAirClips, when set, has one air clip for each of MovingClips, used with it.
    std::string AirClipPath;
    std::vector<std::string> MovingAirClips;
    f32 AirStartSec = 0.0f;
    f32 AirBlendSec = 0.1f;
    f32 AirRiseSpeedMps = 5.0f;
    f32 AirFallSpeedMps = 6.0f;
    // Landing: when the state gives way to Grounded, LandClipPath plays from LandContactSec (its frame of foot contact)
    // over the Grounded pose, fading out over its last LandBlendOutSec. Empty = Grounded takes over at once.
    // MovingLandClips, when set, has one landing clip for each of MovingClips, used with it.
    std::string LandClipPath;
    std::vector<std::string> MovingLandClips;
    f32 LandContactSec = 0.0f;
    f32 LandBlendOutSec = 0.2f;
};

struct AnimationUpperLayerDescription {
    std::string Name;
    std::string ClipPath;
    bool Additive = false;
    bool Looping = true;
    f32 SpineFeatherWeight = 0.45f;
    f32 ChestFeatherWeight = 0.85f;
};

// Motion matching for the Grounded state (MotionMatching.h): when Clips is not empty, the Grounded pose comes from
// a search over these clips instead of locomotion_blend_space_2d. The clips keep their root travel (not in place).
struct MotionMatchingDescription {
    std::vector<std::string> Clips;
    // Every clip is also searchable under each of these playback variants (empty = played as recorded only).
    std::vector<MotionPlaybackVariant> Variants;
    // Time between searches (a jump can also happen at the end of a clip).
    f32 SearchIntervalSec = 0.1f;
    // Jump only when the best frame is cheaper than continuing by more than this (normalized squared distance).
    f32 MinCostImprovement = 0.25f;
    // Half-life of the blend from the pose shown to the frame jumped to, for the upper body (spine, arms, head;
    // 0: Animator.TransitionHalfLifeSec like the legs). Arms swinging in another phase settle over this time instead
    // of snapping across, while the legs keep the short blend that keeps the feet on their steps.
    f32 UpperBodyJumpHalfLifeSec = 0.0f;
    // Future path: velocity reaches the capsule's predicted velocity with this half-life, and its turning rate
    // fades with TurnHalfLifeSec.
    f32 VelocityHalfLifeSec = 0.25f;
    f32 TurnHalfLifeSec = 0.3f;
    // How far ahead the capsule's acceleration is extrapolated to predict where it is heading.
    f32 AccelerationLookaheadSec = 0.3f;
    // Predict the path toward the input direction (velocity and facing), not only from the capsule's current motion.
    bool PredictFromIntent = false;
    // Root follow (0 = off): the character's shown root moves by the clip's own root motion, so a planted foot stays
    // planted, and is pulled back onto the capsule with these half-lives; it never strays farther than the limits.
    f32 RootFollowHalfLifeSec = 0.0f;
    f32 RootYawFollowHalfLifeSec = 0.0f;
    f32 MaxRootOffsetM = 0.3f;
    f32 MaxRootYawOffsetDeg = 45.0f;
    // With root follow, the upper body turns back toward the capsule's facing by this share of the shown body's yaw
    // lag (spread over spine, chest and upper chest, at most MaxTorsoLeadDeg): in a fast capsule turn the torso
    // leads while the legs keep the clip's planted steps. 0 = the whole body turns as one.
    f32 TorsoLeadRatio = 0.0f;
    f32 MaxTorsoLeadDeg = 45.0f;
    // Pull limit (0 = none): each tick the pull moves the root at most RootPullRatio times the clip's own motion
    // (travel and turn), plus the idle rates (the travel rate only while the capsule moves: standing still, the body
    // is never dragged across the floor).
    f32 RootPullRatio = 0.0f;
    f32 IdlePullSpeedMps = 0.1f;
    f32 IdleYawPullDegPerSec = 20.0f;
    // Gait (0 cost = off): wanted speeds above RunSpeedMps ask for running frames, below it for walking ones; a frame
    // of the other gait costs GaitMismatchCost more.
    f32 RunSpeedMps = 2.2f;
    f32 GaitMismatchCost = 0.0f;
    // Gait of a data frame from its own future speed (the query's rule) instead of feet leaving the ground.
    bool GaitFromSpeed = false;
    bool GaitFlightAlsoRuns = false;
    // Never jump to a frame with less than this left before its clip's last searchable frame.
    f32 MinRemainingSec = 0.0f;
    // Starting, stopping and standing (MotionPhase, from the predicted path) prefer a take's frames of that phase:
    // another phase costs this much more (0 = off).
    f32 PhaseMismatchCost = 0.0f;
    // Clips searched only while the character turns by TurnClipMinDeg or more (the predicted facing or the last
    // travel direction against its facing now), so a turn take that fills a gap of the main data never stands in for
    // its straight walking or running. Each is also listed in Clips.
    std::vector<std::string> TurnClips;
    f32 TurnClipMinDeg = 90.0f;
    // Hybrid (off = motion matching plays all of Grounded): once the predicted path has held a steady gait for
    // SteadyGaitHoldSec (no start or stop ahead, facing and travel turning less than SteadyGaitTurnDeg, the shown
    // root within SteadyGaitRootOffsetM of the capsule), the graph's 2D blend space plays; motion matching plays the
    // starts, stops and turns. Each switch fades over (inertialization); the shown root's offset from the capsule
    // fades out under the blend space. The root may also be turned at most half of SteadyGaitTurnDeg.
    bool SteadyGaitBlend = false;
    f32 SteadyGaitHoldSec = 0.3f;
    f32 SteadyGaitTurnDeg = 20.0f;
    f32 SteadyGaitRootOffsetM = 0.15f;
    MotionFeatureWeights Weights{};
    MotionPhaseRules Phases{};
    // Predicted travel over the whole path below which the character counts as coming to rest: the shown root's offset
    // then fades out of the query, so a calm stance is picked instead of shuffling back to the capsule.
    f32 RestingTravelM = 0.5f;
    // A footstep is the other foot becoming the lower one by more than this.
    f32 FootstepMarginM = 0.01f;

    [[nodiscard]] bool IsEnabled() const noexcept {
        return !Clips.empty();
    }
};

// What an AnimationGraphPlayer plays, one `*.animgraph.json` file (content/animation_graphs/): the locomotion of the
// Grounded state (blend space or motion matching, turn-arounds), a clip per other state and the upper-body layers.
struct AnimationGraph {
    std::vector<BlendSpaceSample2D> LocomotionSamples2D;
    // The blend space's clip weights ease toward their new values with this half-life (two lags in a row), so a
    // sudden speed or direction change never swaps the pose within a tick or two. 0 = follow at once.
    f32 BlendWeightHalfLifeSec = 0.06f;
    // Walking off from standing starts the walk cycle at the step the standing feet can take; a start that turns at
    // least this far steps out with the foot on that side, so the legs do not cross.
    core::Degrees FirstStepTurnDeg{20.0f};
    std::vector<AnimationNotifyTriggerDescription> LocomotionNotifies;
    std::map<std::string, AnimationStateClipDescription> StateClips;
    std::map<std::string, AnimationUpperLayerDescription> UpperBodyLayers;
    MotionMatchingDescription MotionMatching;
    TurnAroundDescription TurnAround;
};

// Parses an `*.animgraph.json` document. Unknown keys, wrong types and out-of-range values fail (InvalidData, the
// message names the key's path: `states.Jumping: ...`).
[[nodiscard]] core::Result<AnimationGraph> ParseAnimationGraph(const core::Json& Root);

struct AnimationGraphFormat {
    using Document = AnimationGraph;
    static constexpr std::string_view Name = "Animation graph";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Graph, core::Json& Out);
};

// Loaded graph files by logical path (`engine://animation_graphs/humanoid_blend_space.animgraph.json`).
using AnimationGraphLibrary = platform::JsonFileLibrary<AnimationGraphFormat>;

// Evaluates 2D Gradient Band Interpolation weights (partition of unity >= 0, exact 1.0 at sample).
void EvaluateBlendSpace2DWeights(
    std::span<const BlendSpaceSample2D> Samples,
    const core::Vec2& QueryVelocityLocal,
    std::vector<f32>& OutWeights
);

// Builds a per-joint upper-body feather mask [0..1] from Spine/Chest upwards using Avatar mapping.
void BuildUpperBodyBoneMask(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData* OptionalAvatar,
    f32 SpineFeather,
    f32 ChestFeather,
    std::vector<f32>& OutMask
);

// Applies an Override or Additive upper-body pose onto BasePose weighted by BoneMask * LayerWeight.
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
