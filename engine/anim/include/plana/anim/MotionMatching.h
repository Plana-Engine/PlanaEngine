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

inline constexpr std::array<f32, 3> MotionTrajectoryTimesSec{0.333333f, 0.666667f, 1.0f};
// Time back of the past trajectory points: where the character came from over the last 0.7 s (after O3DE's
// MotionMatching Gem, Apache-2.0 OR MIT: 4 past samples over 0.7 s, the first being now).
inline constexpr std::array<f32, 3> MotionTrajectoryPastTimesSec{0.233333f, 0.466667f, 0.7f};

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
    f32 PastTrajectoryWeight = 0.0f;
};

struct MotionFeatureJoints {
    i32 Hips = -1;
    i32 LeftFoot = -1;
    i32 RightFoot = -1;
};

struct MotionPlaybackVariant {
    f32 TimeScale = 1.0f;
    f32 SpeedScale = 1.0f;

    [[nodiscard]] f32 StrideScale() const noexcept {
        return SpeedScale / TimeScale;
    }
    bool operator==(const MotionPlaybackVariant&) const = default;
};

struct MotionDatabaseClip {
    u32 SourceIndex = 0;
    f32 DurationSec = 0.0f;
    MotionPlaybackVariant Variant{};
};

enum class MotionPhase : u8 {
    Moving,
    Idle,
    Starting,
    Stopping,
};

struct MotionDatabaseFrame {
    u32 ClipIndex = 0;
    f32 TimeSec = 0.0f;
};

struct MotionRoot {
    core::Vec3 PositionM{0.0f, 0.0f, 0.0f};
    f32 YawRad = 0.0f;
};

struct MotionDatabase {
    f32 SampleRateHz = 30.0f;
    std::vector<std::string> ClipPaths;
    std::vector<MotionDatabaseClip> Clips;
    std::vector<MotionDatabaseFrame> Frames;
    std::vector<f32> Features;
    std::array<f32, MotionFeatureCount> Offset{};
    std::array<f32, MotionFeatureCount> Scale{};
    std::vector<std::vector<MotionRoot>> SourceRoots;
    std::vector<u8> FrameRunning;
    std::vector<f32> FrameEndSpeedMps;
    std::vector<f32> FrameRemainingSec;
    std::vector<MotionPhase> FramePhases;
    core::Quat HipsBindModelRotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Frames.empty();
    }
    [[nodiscard]] std::span<const f32> Row(usize FrameIndex) const noexcept {
        return {Features.data() + FrameIndex * MotionFeatureCount, MotionFeatureCount};
    }
};

using MotionClipSampler =
    std::function<void(u32 ClipIndex, f32 TimeSec, std::vector<JointLocalTransform>& OutLocalPoses)>;

struct MotionPhaseRules {
    f32 StandingSpeedMps = 0.2f;
    f32 WindowSec = 0.8f;
    f32 StartingSpeedRatio = 0.6f;
};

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

struct MotionTrajectoryQuery {
    std::array<core::Vec2, MotionTrajectoryTimesSec.size()> PositionsM{};
    std::array<core::Vec2, MotionTrajectoryTimesSec.size()> Directions{};
    bool HasPast = false;
    std::array<core::Vec2, MotionTrajectoryPastTimesSec.size()> PastPositionsM{};
    std::array<core::Vec2, MotionTrajectoryPastTimesSec.size()> PastDirections{};
};

struct MotionRootHistory {
    struct Sample {
        core::DVec2 PositionM{0.0, 0.0};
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

void RecordMotionRootHistory(
    MotionRootHistory& History,
    const core::DVec2& PositionM,
    f32 YawRad,
    f32 DeltaSec
) noexcept;

void ReadMotionRootHistory(const MotionRootHistory& History, MotionTrajectoryQuery& Query) noexcept;

[[nodiscard]] MotionTrajectoryQuery PredictMotionTrajectory(
    const core::Vec2& CurrentVelocityMps,
    const core::Vec2& DesiredVelocityMps,
    f32 VelocityHalfLifeSec,
    f32 YawRateRadPerSec,
    f32 TurnHalfLifeSec
);

[[nodiscard]] MotionTrajectoryQuery PredictGroundTrajectory(
    core::Vec2 Velocity,
    core::Vec2 Intent,
    f32 GoalSpeedMps,
    const core::GroundMoveLimits& Limits
);

struct MotionShownPose {
    core::Mat4 HipsModel{1.0f};
    core::Vec3 LeftFootM{0.0f};
    core::Vec3 RightFootM{0.0f};
    core::Vec3 PreviousHipsM{0.0f};
    core::Vec3 PreviousLeftFootM{0.0f};
    core::Vec3 PreviousRightFootM{0.0f};
    f32 DeltaSec = 0.0f;
};

void BuildMotionQuery(
    const MotionDatabase& Database,
    usize CurrentFrameIndex,
    const MotionShownPose* Shown,
    const MotionTrajectoryQuery& Trajectory,
    std::array<f32, MotionFeatureCount>& OutQuery
);

struct MotionGaitQuery {
    i32 Running = -1;
    f32 MismatchCost = 0.0f;
    f32 RunSpeedMps = 0.0f;
    bool FlightAlsoRuns = false;
    f32 MinRemainingSec = 0.0f;
    std::optional<MotionPhase> Phase;
    f32 PhaseMismatchCost = 0.0f;
    std::span<const u8> ExcludedSources;
};

[[nodiscard]] std::optional<MotionPhase> WantedMotionPhase(
    const MotionTrajectoryQuery& Trajectory,
    const MotionPhaseRules& Rules
) noexcept;

[[nodiscard]] bool IsSteadyGait(
    const MotionTrajectoryQuery& Trajectory,
    f32 MaxTurnRad,
    const MotionPhaseRules& Rules
) noexcept;

[[nodiscard]] std::vector<MotionPhase> LabelMotionPhases(
    std::span<const MotionRoot> Roots,
    f32 SampleRateHz,
    const MotionPhaseRules& Rules
);

struct MotionSearchResult {
    i64 FrameIndex = -1;
    f32 Cost = 0.0f;
};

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

[[nodiscard]] MotionSearchResult SearchMotionDatabase(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    i64 ExcludeClipIndex = -1,
    f32 ExcludeTimeSec = 0.0f,
    f32 ExcludeWindowSec = 0.0f,
    const MotionGaitQuery& Gait = {}
);

[[nodiscard]] f32 MotionFrameCost(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    usize FrameIndex,
    const MotionGaitQuery& Gait = {}
) noexcept;

[[nodiscard]] MotionCostBreakdown MotionFrameCostBreakdown(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    usize FrameIndex,
    const MotionGaitQuery& Gait = {}
) noexcept;

[[nodiscard]] MotionRoot SampleMotionRoot(const MotionDatabase& Database, u32 SourceIndex, f32 TimeSec) noexcept;

[[nodiscard]] i64 FindMotionFrame(const MotionDatabase& Database, u32 ClipIndex, f32 TimeSec) noexcept;

struct LocomotionTrajectoryState {
    bool Predicted = false;
    MotionTrajectoryQuery Path{};
    bool HasPrevious = false;
    core::Vec2 PreviousVelocityMps{0.0f, 0.0f};
    f32 PreviousYawRad = 0.0f;
    f32 YawRateRadPerSec = 0.0f;
};

struct MotionMatchingState {
    bool Active = false;
    i32 ClipIndex = -1;
    f32 ClipTimeSec = 0.0f;
    f32 SinceSearchSec = 0.0f;
    i64 CurrentFrame = -1;
    bool JumpPending = false;
    bool JumpFromValid = false;
    i32 JumpFromClipIndex = -1;
    f32 JumpFromTimeSec = 0.0f;
    MotionTrajectoryQuery LastQuery{};
    i32 LowerFoot = -1;
    bool HasRootFollow = false;
    core::Vec2 RootOffsetM{0.0f, 0.0f};
    f32 RootYawOffsetRad = 0.0f;
    core::DVec2 PreviousEntityPositionM{0.0, 0.0};
    f32 PreviousEntityYawRad = 0.0f;
    std::array<core::DVec2, MotionTrajectoryTimesSec.size()> PredictedPathWorldM{};
    std::array<core::DVec2, MotionTrajectoryTimesSec.size()> PlayingPathWorldM{};
    u32 TeleportSerial = 0;
    MotionRootHistory History;
    f32 LastCost = 0.0f;
    u32 JumpCount = 0;
    bool OwnsTransition = false;
    bool SteadyGaitBlend = false;
    f32 SteadyGaitSec = 0.0f;
    u32 SourceSwitchCount = 0;
    MotionCostBreakdown CurrentBreakdown{};
    MotionCostBreakdown BestBreakdown{};
};

[[nodiscard]] core::Quat BindModelRotation(const asset::SkeletonAssetData& Skeleton, i32 Joint) noexcept;

[[nodiscard]] MotionRoot ComputeMotionRoot(
    const core::Mat4& HipsModelMatrix,
    const core::Quat& HipsBindModelRotation
) noexcept;

void RemoveMotionRoot(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJoint,
    const MotionRoot& Root,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<JointLocalTransform>& InOutLocalPoses
);

}  // namespace plana::anim
