#pragma once

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Motion matching: instead of a hand-built blend tree, every tick-group the animation searches a database of
// motion capture frames for the one whose pose and future path best match the character's, and plays on from
// there (jumps fade with inertialization). Method: S. Clavet, "Motion Matching and The Road to Next-Gen Animation"
// (GDC 2016); feature layout after D. Holden's Motion-Matching sample (MIT, theorangeduck.com). Pure functions:
// the same database and query always give the same frame (brute-force search, ties to the lowest frame index).

// Time ahead of the trajectory points (positions and facing directions) in every feature row.
inline constexpr std::array<f32, 3> MotionTrajectoryTimesSec{0.333333f, 0.666667f, 1.0f};
// Time back of the past trajectory points: where the character came from over the last 0.7 s (after O3DE's
// MotionMatching Gem, Apache-2.0 OR MIT: 4 past samples over 0.7 s, the first being now).
inline constexpr std::array<f32, 3> MotionTrajectoryPastTimesSec{0.233333f, 0.466667f, 0.7f};

// Feature row layout (character frame: origin = hips on the ground, core::Axis: forward -Z, right +X):
// [0..5] left/right foot position, [6..11] left/right foot velocity, [12..14] hips velocity,
// [15..20] trajectory positions (x, z per point), [21..26] trajectory facing directions (x, z per point),
// [27..32] past trajectory positions, [33..38] past trajectory facing directions.
inline constexpr usize MotionFeatureCount = 39;
inline constexpr usize MotionFeatureFootPositionOffset = 0;
inline constexpr usize MotionFeatureFootVelocityOffset = 6;
inline constexpr usize MotionFeatureHipsVelocityOffset = 12;
inline constexpr usize MotionFeatureTrajectoryPositionOffset = 15;
inline constexpr usize MotionFeatureTrajectoryDirectionOffset = 21;
inline constexpr usize MotionFeaturePastPositionOffset = 27;
inline constexpr usize MotionFeaturePastDirectionOffset = 33;

struct MotionFeatureWeights {
    f32 FootPositionWeight = 0.75f;
    f32 FootVelocityWeight = 1.0f;
    f32 HipsVelocityWeight = 1.0f;
    f32 TrajectoryPositionWeight = 1.0f;
    f32 TrajectoryDirectionWeight = 1.5f;
    // Past path (positions and facing). 0 = ignored: the playing frame's own past is copied into the query.
    f32 PastTrajectoryWeight = 0.0f;
};

// Joints the features read (-1 = missing: the database is empty).
struct MotionFeatureJoints {
    i32 Hips = -1;
    i32 LeftFoot = -1;
    i32 RightFoot = -1;
};

// A clip played faster (TimeScale: clip seconds per second) and travelling farther (SpeedScale: travel speed
// multiplier; the part above TimeScale comes from longer strides, so SpeedScale / TimeScale is the stride scale
// stride warping applies). Lets walk and run takes cover the speeds and turn rates between and above them.
struct MotionPlaybackVariant {
    f32 TimeScale = 1.0f;
    f32 SpeedScale = 1.0f;

    [[nodiscard]] f32 StrideScale() const noexcept {
        return SpeedScale / TimeScale;
    }
    bool operator==(const MotionPlaybackVariant&) const = default;
};

// One playable clip of the database: a source clip under one playback variant.
struct MotionDatabaseClip {
    u32 SourceIndex = 0;
    f32 DurationSec = 0.0f;
    MotionPlaybackVariant Variant{};
};

// What a frame of a whole take is doing, labeled from its root path when the database is built: standing, setting
// off from standing, coming to a stop, or anything else (walking, running, turning on the move).
enum class MotionPhase : u8 {
    Moving,
    Idle,
    Starting,
    Stopping,
};

// One searchable frame: which database clip, at which time of its source clip.
struct MotionDatabaseFrame {
    u32 ClipIndex = 0;
    f32 TimeSec = 0.0f;
};

// Root of a sampled clip pose in model space: the hips projected to the ground and their facing yaw.
struct MotionRoot {
    core::Vec3 PositionM{0.0f, 0.0f, 0.0f};
    f32 YawRad = 0.0f;
};

// Searchable frames of a set of clips and their normalized feature rows. Built once per (skeleton, clip set).
struct MotionDatabase {
    f32 SampleRateHz = 30.0f;
    // Source clips, and the playable clips: every source clip under every variant (source-major order).
    std::vector<std::string> ClipPaths;
    std::vector<MotionDatabaseClip> Clips;
    std::vector<MotionDatabaseFrame> Frames;
    // Frames.size() rows of MotionFeatureCount values, already normalized: (raw - Offset) / Scale.
    std::vector<f32> Features;
    std::array<f32, MotionFeatureCount> Offset{};
    std::array<f32, MotionFeatureCount> Scale{};
    // Per source clip, the root path at SampleRateHz (hips on the ground and their facing, gait wobble filtered
    // out): playback moves this root onto the capsule.
    std::vector<std::vector<MotionRoot>> SourceRoots;
    // Per frame: 1 = a running gait (both feet leave the ground within a quarter second), 0 = walking or standing.
    std::vector<u8> FrameRunning;
    // Per frame: planar root speed over the last segment of its future path (as the query's wanted gait reads it).
    std::vector<f32> FrameEndSpeedMps;
    // Per frame: seconds until its clip's last searchable frame.
    std::vector<f32> FrameRemainingSec;
    // Per frame: its MotionPhase.
    std::vector<MotionPhase> FramePhases;
    // Hips joint bind rotation in model space: its forward axis is the character's facing.
    core::Quat HipsBindModelRotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Frames.empty();
    }
    [[nodiscard]] std::span<const f32> Row(usize FrameIndex) const noexcept {
        return {Features.data() + FrameIndex * MotionFeatureCount, MotionFeatureCount};
    }
};

// Fills OutLocalPoses with source clip ClipIndex's pose at TimeSec (not looping). Supplied by the caller
// (AnimationEngine samples through its retargeting path).
using MotionClipSampler =
    std::function<void(u32 ClipIndex, f32 TimeSec, std::vector<JointLocalTransform>& OutLocalPoses)>;

// When a take (and the predicted path) stands, sets off or comes to a stop: the rules MotionPhase is told by.
struct MotionPhaseRules {
    // Below this planar speed the character stands.
    f32 StandingSpeedMps = 0.2f;
    // A take sets off for this long after standing and comes to a stop over this long before it.
    f32 WindowSec = 0.8f;
    // The predicted path sets off while its first segment is slower than this share of its last one.
    f32 StartingSpeedRatio = 0.6f;
};

// Samples every clip at SampleRateHz and builds the feature rows of every clip under every variant (empty = one
// plain variant). A frame is searchable while its whole future trajectory (MotionTrajectoryTimesSec) stays inside
// its clip, so clips must keep their root travel (not in place) and be longer than the last trajectory time.
[[nodiscard]] MotionDatabase BuildMotionDatabase(
    const asset::SkeletonAssetData& Skeleton,
    const MotionFeatureJoints& Joints,
    std::span<const std::string> ClipPaths,
    std::span<const f32> ClipDurationsSec,
    std::span<const MotionPlaybackVariant> Variants,
    const MotionClipSampler& Sampler,
    const MotionFeatureWeights& Weights,
    const MotionPhaseRules& PhaseRules,
    f32 SampleRateHz = 30.0f
);

// Raw (not normalized) trajectory part of a query, in the character frame.
struct MotionTrajectoryQuery {
    std::array<core::Vec2, MotionTrajectoryTimesSec.size()> PositionsM{};
    std::array<core::Vec2, MotionTrajectoryTimesSec.size()> Directions{};
    // Where the character was (MotionTrajectoryPastTimesSec ago); without HasPast the query copies the playing
    // frame's own past.
    bool HasPast = false;
    std::array<core::Vec2, MotionTrajectoryPastTimesSec.size()> PastPositionsM{};
    std::array<core::Vec2, MotionTrajectoryPastTimesSec.size()> PastDirections{};
};

// Recent path of the shown character root (world [x, z] and facing yaw), at most SampleRateHz samples a second
// whatever the tick rate, enough to read MotionTrajectoryPastTimesSec back.
struct MotionRootHistory {
    struct Sample {
        core::Vec2 PositionM{0.0f, 0.0f};
        f32 YawRad = 0.0f;
        f32 TimeSec = 0.0f;
    };
    static constexpr usize Capacity = 64;
    static constexpr f32 SampleRateHz = 60.0f;
    std::array<Sample, Capacity> Samples{};
    usize Count = 0;
    usize Newest = 0;
    f32 NowSec = 0.0f;
};

// Advances the history clock by DeltaSec and records the root there (moves the newest sample instead when it is
// under 1 / SampleRateHz old, so any tick or frame rate covers the same time span).
void RecordMotionRootHistory(
    MotionRootHistory& History,
    const core::Vec2& PositionM,
    f32 YawRad,
    f32 DeltaSec
) noexcept;

// Fills Query's past points from History, in the frame of the newest sample (HasPast stays false while the
// history is empty). Before the oldest sample the character counts as having stood there.
void ReadMotionRootHistory(const MotionRootHistory& History, MotionTrajectoryQuery& Query) noexcept;

// Predicts where the character will be: velocity springs from CurrentVelocityMps toward DesiredVelocityMps (both
// character frame [x, z]) with VelocityHalfLifeSec; facing turns at YawRateRadPerSec, slowing to a stop with
// TurnHalfLifeSec. Closed form (D. Holden, "Spring-It-On"), so any frame rate gives the same path.
[[nodiscard]] MotionTrajectoryQuery PredictMotionTrajectory(
    const core::Vec2& CurrentVelocityMps,
    const core::Vec2& DesiredVelocityMps,
    f32 VelocityHalfLifeSec,
    f32 YawRateRadPerSec,
    f32 TurnHalfLifeSec
);

// Predicts where the character will be by stepping its mover's own ground rules forward (core::StepGroundVelocity,
// facing eased toward the input) from Velocity toward the input direction at GoalSpeedMps, all in the
// character frame [x, z]. The predicted path is then the one the mover will take.
[[nodiscard]] MotionTrajectoryQuery PredictGroundTrajectory(
    core::Vec2 Velocity,
    core::Vec2 Intent,
    f32 GoalSpeedMps,
    const core::GroundMoveLimits& Limits
);

// The feature joints in the pose shown now (the hips' model matrix, the feet's model positions) and one tick (DeltaSec)
// before: the pose a search starts from when no frame plays (after a jump, a teleport).
struct MotionShownPose {
    core::Mat4 HipsModel{1.0f};
    core::Vec3 LeftFootM{0.0f};
    core::Vec3 RightFootM{0.0f};
    core::Vec3 PreviousHipsM{0.0f};
    core::Vec3 PreviousLeftFootM{0.0f};
    core::Vec3 PreviousRightFootM{0.0f};
    f32 DeltaSec = 0.0f;
};

// Builds a normalized query: pose features copied from the database row of the frame now playing, or, when none
// plays (CurrentFrameIndex out of range), measured on Shown (nullptr: the database average, as for a character that
// shows no pose yet); trajectory features from Trajectory (its past too when HasPast, else the playing row's past).
void BuildMotionQuery(
    const MotionDatabase& Database,
    usize CurrentFrameIndex,
    const MotionShownPose* Shown,
    const MotionTrajectoryQuery& Trajectory,
    std::array<f32, MotionFeatureCount>& OutQuery
);

// Wanted gait (-1 = any): a frame of the other gait costs MismatchCost more, so a walk is never played by a slow jog
// of the same speed (the trajectory alone cannot tell them apart).
struct MotionGaitQuery {
    i32 Running = -1;
    f32 MismatchCost = 0.0f;
    // > 0: a frame runs when its FrameEndSpeedMps is above this (the query's own rule) instead of FrameRunning.
    f32 RunSpeedMps = 0.0f;
    // With RunSpeedMps: a frame whose feet leave the ground (FrameRunning) runs too, at any speed.
    bool FlightAlsoRuns = false;
    // Frames with less than this left before their clip's last searchable frame are never picked.
    f32 MinRemainingSec = 0.0f;
    // Wanted phase (none = any): a frame of another phase costs PhaseMismatchCost more, so a start or a stop plays
    // a take's own start or stop instead of a walking frame that happens to fit the trajectory.
    std::optional<MotionPhase> Phase;
    f32 PhaseMismatchCost = 0.0f;
    // Per source clip (MotionDatabaseClip::SourceIndex), empty = none: 1 = its frames are never picked.
    std::span<const u8> ExcludedSources;
};

// Phase the character is in from its predicted path (speed over its first and last segments), or none while it
// simply moves.
[[nodiscard]] std::optional<MotionPhase> WantedMotionPhase(
    const MotionTrajectoryQuery& Trajectory,
    const MotionPhaseRules& Rules
) noexcept;

// The predicted path holds a steady gait: standing, or moving with no start or stop ahead while the facing and the
// travel direction turn less than MaxTurnRad over the whole path.
[[nodiscard]] bool IsSteadyGait(
    const MotionTrajectoryQuery& Trajectory,
    f32 MaxTurnRad,
    const MotionPhaseRules& Rules
) noexcept;

// Labels every sample of a root path (SampleRateHz) with its MotionPhase.
[[nodiscard]] std::vector<MotionPhase> LabelMotionPhases(
    std::span<const MotionRoot> Roots,
    f32 SampleRateHz,
    const MotionPhaseRules& Rules
);

struct MotionSearchResult {
    i64 FrameIndex = -1;
    f32 Cost = 0.0f;
};

// One frame's cost split by feature group: each part is the weighted squared distance of that group's columns
// (weights are folded into the normalization, so the parts add up to MotionFrameCost). Shows which features
// decided a search, for tuning MotionFeatureWeights.
struct MotionCostBreakdown {
    f32 FootPosition = 0.0f;
    f32 FootVelocity = 0.0f;
    f32 HipsVelocity = 0.0f;
    f32 TrajectoryPosition = 0.0f;
    f32 TrajectoryDirection = 0.0f;
    f32 PastTrajectoryPosition = 0.0f;
    f32 PastTrajectoryDirection = 0.0f;
    f32 GaitMismatch = 0.0f;

    [[nodiscard]] f32 Total() const noexcept {
        return FootPosition + FootVelocity + HipsVelocity + TrajectoryPosition + TrajectoryDirection +
            PastTrajectoryPosition + PastTrajectoryDirection + GaitMismatch;
    }
};

// Brute-force nearest frame (squared distance), skipping frames of ExcludeClipIndex within ExcludeWindowSec of
// ExcludeTimeSec (the clip already playing: continuing it is judged separately). Ties keep the lowest index.
[[nodiscard]] MotionSearchResult SearchMotionDatabase(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    i64 ExcludeClipIndex = -1,
    f32 ExcludeTimeSec = 0.0f,
    f32 ExcludeWindowSec = 0.0f,
    const MotionGaitQuery& Gait = {}
);

// Squared distance from Query to one frame's row.
[[nodiscard]] f32 MotionFrameCost(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    usize FrameIndex,
    const MotionGaitQuery& Gait = {}
) noexcept;

// MotionFrameCost split by feature group (all parts infinite when FrameIndex or Query is invalid).
[[nodiscard]] MotionCostBreakdown MotionFrameCostBreakdown(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    usize FrameIndex,
    const MotionGaitQuery& Gait = {}
) noexcept;

// Filtered root of source clip SourceIndex at TimeSec (clamped to the clip).
[[nodiscard]] MotionRoot SampleMotionRoot(const MotionDatabase& Database, u32 SourceIndex, f32 TimeSec) noexcept;

// Index of the database frame nearest to ClipIndex / TimeSec (-1 = clip has no searchable frames).
[[nodiscard]] i64 FindMotionFrame(const MotionDatabase& Database, u32 ClipIndex, f32 TimeSec) noexcept;

// The path the character is heading along (AnimatorRuntimeComponent::Trajectory), predicted every tick by
// anim.trajectory from the capsule's movement, in the character frame (core::Axis: forward -Z, right +X).
struct LocomotionTrajectoryState {
    // Whether Path is this tick's prediction (false while the character does not use motion matching or is not on the
    // ground).
    bool Predicted = false;
    // Future points only (MotionTrajectoryTimesSec ahead); the search adds the past.
    MotionTrajectoryQuery Path{};
    // Capsule velocity of the last tick (model frame [x, z]), its facing yaw, and the facing turn rate measured from
    // them.
    bool HasPrevious = false;
    core::Vec2 PreviousVelocityMps{0.0f, 0.0f};
    f32 PreviousYawRad = 0.0f;
    f32 YawRateRadPerSec = 0.0f;
};

// Carried motion matching playback of one entity (AnimatorRuntimeComponent::MotionMatching). anim.motion_matching
// advances the clip and searches; a jump it decides is played by anim.pose, which fades the pose over from the clip
// the search left (JumpPending, JumpFrom*).
struct MotionMatchingState {
    bool Active = false;
    // Database clip playing (MotionDatabase::Clips) and its source clip time (seconds, not looping).
    i32 ClipIndex = -1;
    f32 ClipTimeSec = 0.0f;
    f32 SinceSearchSec = 0.0f;
    // Database frame of ClipIndex / ClipTimeSec after this tick's search (-1 = none).
    i64 CurrentFrame = -1;
    // The search of this tick jumped; JumpFromValid: a clip was playing before (ClipIndex / time it left), so the
    // pose fades over from it.
    bool JumpPending = false;
    bool JumpFromValid = false;
    i32 JumpFromClipIndex = -1;
    f32 JumpFromTimeSec = 0.0f;
    // The trajectory the last search matched: the predicted path seen from the shown root, with its past.
    MotionTrajectoryQuery LastQuery{};
    // Foot carrying the weight (0 left, 1 right, -1 not measured yet): a change is a footstep.
    i32 LowerFoot = -1;
    // Root follow: how far the shown root is ahead of the capsule (world [x, z]) and turned from its facing, and the
    // entity's position and facing yaw last tick.
    bool HasRootFollow = false;
    core::Vec2 RootOffsetM{0.0f, 0.0f};
    f32 RootYawOffsetRad = 0.0f;
    core::Vec2 PreviousEntityPositionM{0.0f, 0.0f};
    f32 PreviousEntityYawRad = 0.0f;
    // For the locomotion debug draw (character.locomotion_debug_draw), world [x, z] points
    // MotionTrajectoryTimesSec ahead: the path predicted from the capsule, and the playing clip's own path from the
    // shown root.
    std::array<core::Vec2, MotionTrajectoryTimesSec.size()> PredictedPathWorldM{};
    std::array<core::Vec2, MotionTrajectoryTimesSec.size()> PlayingPathWorldM{};
    // The entity's TransformComponent::TeleportSerial last search: a change starts the search and the root follow over.
    u32 TeleportSerial = 0;
    // Path the shown root took (past trajectory features).
    MotionRootHistory History;
    // Telemetry: cost of the frame playing after the last search and how many jumps searches made. At the last
    // search, CurrentBreakdown is the clip playing (all infinite when it could not continue) and BestBreakdown the
    // best other frame; a jump happens when the best is cheaper by MinCostImprovement.
    f32 LastCost = 0.0f;
    u32 JumpCount = 0;
    // The offset fading in the pose inertialization comes from a jump (the upper body fades with
    // UpperBodyJumpHalfLifeSec).
    bool OwnsTransition = false;
    // Hybrid (MotionMatchingDescription::SteadyGaitBlend): the blend space plays this steady stretch instead of the
    // database, how long the gait has been steady while motion matching played, and how many times the source
    // switched (each switch is a pose jump for the foot adjustments).
    bool SteadyGaitBlend = false;
    f32 SteadyGaitSec = 0.0f;
    u32 SourceSwitchCount = 0;
    MotionCostBreakdown CurrentBreakdown{};
    MotionCostBreakdown BestBreakdown{};
};

// Bind rotation of a joint in model space.
[[nodiscard]] core::Quat BindModelRotation(const asset::SkeletonAssetData& Skeleton, i32 Joint) noexcept;

[[nodiscard]] MotionRoot ComputeMotionRoot(
    const core::Mat4& HipsModelMatrix,
    const core::Quat& HipsBindModelRotation
) noexcept;

// Moves a sampled clip pose so its root sits at the model origin facing forward (the capsule carries the travel).
// Assumes the joints above the hips are not animated (true for cooked humanoid clips).
void RemoveMotionRoot(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJoint,
    const MotionRoot& Root,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<JointLocalTransform>& InOutLocalPoses
);

}  // namespace plana::anim
