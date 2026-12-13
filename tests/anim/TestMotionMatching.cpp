#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "CharacterWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/MotionMatching.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Angle.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;

namespace {

// Root -> Hips -> {LeftFoot, RightFoot}: just enough for the features (hips travel, feet swing).
asset::SkeletonAssetData MakeWalkerSkeleton() {
    asset::SkeletonAssetData Skeleton;
    Skeleton.LogicalPath = "test/walker";
    Skeleton.Joints.resize(4);
    Skeleton.Joints[0].Name = "Root";
    Skeleton.Joints[1].Name = "Hips";
    Skeleton.Joints[1].ParentIndex = 0;
    Skeleton.Joints[1].BindTranslation = core::Vec3{0.0f, 0.9f, 0.0f};
    Skeleton.Joints[2].Name = "LeftFoot";
    Skeleton.Joints[2].ParentIndex = 1;
    Skeleton.Joints[2].BindTranslation = core::Vec3{-0.1f, -0.8f, 0.0f};
    Skeleton.Joints[3].Name = "RightFoot";
    Skeleton.Joints[3].ParentIndex = 1;
    Skeleton.Joints[3].BindTranslation = core::Vec3{0.1f, -0.8f, 0.0f};
    return Skeleton;
}

struct WalkerClip {
    f32 SpeedMps = 1.0f;
    f32 TurnRateRadPerSec = 0.0f;
    // Sideways hips sway (meters, at 1.6 Hz), as a walking gait shifts the weight from foot to foot.
    f32 SwayM = 0.0f;
    // Both feet leave the ground together every stride (a running gait).
    bool Hops = false;
};

// Hips travel along a circle (or a line) at SpeedMps with their facing (forward -Z, core::Axis) following the path;
// a positive turn rate turns left. The feet swing.
void SampleWalker(
    const asset::SkeletonAssetData& Skeleton,
    const WalkerClip& Clip,
    f32 TimeSec,
    std::vector<anim::JointLocalTransform>& OutPose
) {
    OutPose.assign(Skeleton.Joints.size(), anim::JointLocalTransform{});
    for (usize Joint = 0; Joint < Skeleton.Joints.size(); ++Joint) {
        OutPose[Joint].Translation = Skeleton.Joints[Joint].BindTranslation;
    }
    const f32 Yaw = Clip.TurnRateRadPerSec * TimeSec;
    core::Vec3 Position{0.0f, 0.9f, -Clip.SpeedMps * TimeSec};
    if (std::abs(Clip.TurnRateRadPerSec) > 1e-5f) {
        const f32 Radius = Clip.SpeedMps / Clip.TurnRateRadPerSec;
        Position = core::Vec3{-Radius * (1.0f - std::cos(Yaw)), 0.9f, -Radius * std::sin(Yaw)};
    }
    Position.x -= Clip.SwayM * std::sin(2.0f * std::numbers::pi_v<f32> * 1.6f * TimeSec);
    OutPose[1].Translation = Position;
    OutPose[1].Rotation = glm::angleAxis(Yaw, core::Vec3{0.0f, 1.0f, 0.0f});
    const f32 Swing = 0.25f * std::sin(2.0f * std::numbers::pi_v<f32> * TimeSec * (0.8f + Clip.SpeedMps * 0.4f));
    OutPose[2].Translation.z -= Swing;
    OutPose[3].Translation.z += Swing;
    if (Clip.Hops) {
        const f32 Lift = 0.12f * std::max(0.0f, std::sin(2.0f * std::numbers::pi_v<f32> * 2.5f * TimeSec));
        OutPose[2].Translation.y += Lift;
        OutPose[3].Translation.y += Lift;
    }
}

anim::MotionDatabase BuildWalkerDatabase(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<WalkerClip>& Clips,
    const std::vector<anim::MotionPlaybackVariant>& Variants = {}
) {
    std::vector<std::string> Paths;
    std::vector<f32> Durations;
    for (usize Index = 0; Index < Clips.size(); ++Index) {
        Paths.push_back("clip" + std::to_string(Index));
        Durations.push_back(4.0f);
    }
    const anim::MotionClipSampler Sampler =
        [&](u32 ClipIndex, f32 TimeSec, std::vector<anim::JointLocalTransform>& Out) {
            SampleWalker(Skeleton, Clips[ClipIndex], TimeSec, Out);
        };
    return anim::BuildMotionDatabase(
        Skeleton,
        anim::MotionFeatureJoints{.Hips = 1, .LeftFoot = 2, .RightFoot = 3},
        Paths,
        Durations,
        Variants,
        Sampler,
        anim::MotionFeatureWeights{},
        anim::MotionPhaseRules{}
    );
}

}  // namespace

namespace {

// The walker's pose at TimeSec and one tick before, measured as a shown pose.
anim::MotionShownPose ShownWalkerPose(
    const asset::SkeletonAssetData& Skeleton,
    const WalkerClip& Clip,
    f32 TimeSec,
    f32 DeltaSec
) {
    std::vector<anim::JointLocalTransform> Pose;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    SampleWalker(Skeleton, Clip, TimeSec - DeltaSec, Pose);
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
    anim::MotionShownPose Shown;
    Shown.PreviousHipsM = core::Vec3{Model[1][3]};
    Shown.PreviousLeftFootM = core::Vec3{Model[2][3]};
    Shown.PreviousRightFootM = core::Vec3{Model[3][3]};
    SampleWalker(Skeleton, Clip, TimeSec, Pose);
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
    Shown.HipsModel = Model[1];
    Shown.LeftFootM = core::Vec3{Model[2][3]};
    Shown.RightFootM = core::Vec3{Model[3][3]};
    Shown.DeltaSec = DeltaSec;
    return Shown;
}

}  // namespace

TEST_CASE("A motion search with no frame playing starts from the pose shown", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const WalkerClip Slow{.SpeedMps = 0.5f};
    const WalkerClip Fast{.SpeedMps = 3.5f, .Hops = true};
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, {Slow, Fast});
    // A straight path at 2 m/s, as far from either clip's speed: the pose decides.
    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 0.0f, 0.3f);

    // The shown pose reads the database frame's pose features: its feet, and the velocities of the feet and hips over
    // the tick before (the database frame a tick earlier, whose velocities look a tick ahead).
    const f32 TickSec = 1.0f / Database.SampleRateHz;
    const auto FastFrame = static_cast<usize>(anim::FindMotionFrame(Database, 1, 2.0f));
    REQUIRE(FastFrame > 0);
    std::array<f32, anim::MotionFeatureCount> Query{};
    const anim::MotionShownPose Shown = ShownWalkerPose(Skeleton, Fast, Database.Frames[FastFrame].TimeSec, TickSec);
    anim::BuildMotionQuery(Database, Database.Frames.size(), &Shown, Path, Query);
    for (usize Column = 0; Column < anim::MotionFeatureTrajectoryPositionOffset; ++Column) {
        INFO("feature " << Column);
        const usize Frame = Column < 6 ? FastFrame : FastFrame - 1;
        CHECK(Query[Column] == Approx(Database.Row(Frame)[Column]).margin(0.02f));
    }

    // The fast body finds the fast clip; without a shown pose the pose part of the query is the database average.
    const anim::MotionSearchResult FromShown = anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.2f);
    REQUIRE(FromShown.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(FromShown.FrameIndex)].ClipIndex == 1u);
    anim::BuildMotionQuery(Database, Database.Frames.size(), nullptr, Path, Query);
    for (usize Column = 0; Column < anim::MotionFeatureTrajectoryPositionOffset; ++Column) {
        CHECK(Query[Column] == 0.0f);
    }
}

TEST_CASE("Motion trajectory prediction follows the velocity spring and the turn rate", "[anim][motionmatching]") {
    const anim::MotionTrajectoryQuery Straight =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 0.0f, 0.3f);
    for (usize Point = 0; Point < anim::MotionTrajectoryTimesSec.size(); ++Point) {
        CHECK(Straight.PositionsM[Point].x == Approx(0.0f).margin(1e-5f));
        CHECK(Straight.PositionsM[Point].y == Approx(-2.0f * anim::MotionTrajectoryTimesSec[Point]).epsilon(1e-4f));
        CHECK(Straight.Directions[Point].y == Approx(-1.0f));
    }

    // Starting from rest toward 2 m/s forward (-Z): behind the constant-speed path, but catching up.
    const anim::MotionTrajectoryQuery Start =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 0.0f, 0.3f);
    CHECK(Start.PositionsM[0].y < 0.0f);
    CHECK(Start.PositionsM[2].y > -2.0f);
    CHECK(Start.PositionsM[1].y - Start.PositionsM[2].y > Start.PositionsM[0].y - Start.PositionsM[1].y);

    // Turning left (positive yaw rate): the facing swings toward -X and keeps turning less as the rate fades.
    const anim::MotionTrajectoryQuery Turn =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 2.0f, 0.3f);
    CHECK(Turn.Directions[0].x < 0.0f);
    CHECK(Turn.Directions[2].x < Turn.Directions[0].x);
    const f32 FirstTurn = core::YawOfXz(Turn.Directions[0]);
    const f32 LastTurn = core::YawOfXz(Turn.Directions[2]);
    CHECK(FirstTurn > 0.0f);
    CHECK(LastTurn - FirstTurn < FirstTurn * 2.0f);
}

TEST_CASE("A steady gait is a path with no start, stop or turn ahead", "[anim][motionmatching]") {
    const f32 MaxTurnRad = glm::radians(20.0f);
    const auto Predict = [](core::Vec2 VelocityMps, core::Vec2 GoalMps, f32 YawRateRadPerSec) {
        return anim::PredictMotionTrajectory(VelocityMps, GoalMps, 0.25f, YawRateRadPerSec, 0.3f);
    };
    // Walking or strafing straight on, and standing still.
    // Walking (forward is -Z in the character frame) or strafing straight on, and standing still.
    CHECK(anim::IsSteadyGait(Predict({0.0f, -1.6f}, {0.0f, -1.6f}, 0.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    CHECK(anim::IsSteadyGait(Predict({-1.0f, 0.0f}, {-1.0f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    CHECK(anim::IsSteadyGait(Predict({0.0f, 0.0f}, {0.0f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    // Setting off, stopping, turning the facing, and swinging the travel around.
    CHECK_FALSE(anim::IsSteadyGait(Predict({0.0f, 0.0f}, {0.0f, -1.6f}, 0.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    CHECK_FALSE(anim::IsSteadyGait(Predict({0.0f, -1.6f}, {0.0f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    CHECK_FALSE(anim::IsSteadyGait(Predict({0.0f, -1.6f}, {0.0f, -1.6f}, 3.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    CHECK_FALSE(anim::IsSteadyGait(Predict({0.0f, -1.6f}, {-1.6f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    // A slight drift stays steady; a wider limit lets a gentle curve through.
    CHECK(anim::IsSteadyGait(Predict({0.0f, -1.6f}, {-0.2f, -1.6f}, 0.0f), MaxTurnRad, anim::MotionPhaseRules{}));
    CHECK(
        anim::IsSteadyGait(Predict({0.0f, -1.6f}, {0.0f, -1.6f}, 0.3f), glm::radians(60.0f), anim::MotionPhaseRules{})
    );
}

TEST_CASE("Motion database search finds the clip that matches the requested path", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const std::vector<WalkerClip> Clips{
        WalkerClip{.SpeedMps = 1.0f},
        WalkerClip{.SpeedMps = 3.0f},
        WalkerClip{.SpeedMps = 1.5f, .TurnRateRadPerSec = 1.2f},
    };
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, Clips);
    // 4 s clips at 30 Hz keep the frames whose 1 s future stays inside: 0 .. 3 s.
    REQUIRE(Database.Frames.size() == usize{3} * 91u);
    REQUIRE(Database.Features.size() == Database.Frames.size() * anim::MotionFeatureCount);

    // Raw features of a straight 1 m/s frame: the future hips sit 1 m ahead after 1 s, facing straight on.
    const auto SlowFrame = static_cast<usize>(anim::FindMotionFrame(Database, 0, 1.0f));
    const std::span<const f32> Row = Database.Row(SlowFrame);
    const usize FarZ = anim::MotionFeatureTrajectoryPositionOffset + 5;
    CHECK(Row[FarZ] * Database.Scale[FarZ] + Database.Offset[FarZ] == Approx(-1.0f).margin(1e-3f));

    auto SearchFor = [&](const core::Vec2& VelocityMps, f32 TurnRate, usize PoseFrame) {
        const anim::MotionTrajectoryQuery Path =
            anim::PredictMotionTrajectory(VelocityMps, VelocityMps, 0.25f, TurnRate, 10.0f);
        std::array<f32, anim::MotionFeatureCount> Query{};
        anim::BuildMotionQuery(Database, PoseFrame, nullptr, Path, Query);
        return anim::SearchMotionDatabase(Database, Query);
    };
    // The pose part pulls toward the frame playing, so ask for 3 m/s from the middle speed (the turning clip).
    const auto MiddleFrame = static_cast<usize>(anim::FindMotionFrame(Database, 2, 1.0f));
    const anim::MotionSearchResult Fast = SearchFor(core::Vec2{0.0f, -3.0f}, 0.0f, MiddleFrame);
    REQUIRE(Fast.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(Fast.FrameIndex)].ClipIndex == 1u);
    const anim::MotionSearchResult Slow = SearchFor(core::Vec2{0.0f, -1.0f}, 0.0f, SlowFrame);
    CHECK(Database.Frames[static_cast<usize>(Slow.FrameIndex)].ClipIndex == 0u);
    const anim::MotionSearchResult Turning = SearchFor(core::Vec2{0.0f, -1.5f}, 1.2f, SlowFrame);
    CHECK(Database.Frames[static_cast<usize>(Turning.FrameIndex)].ClipIndex == 2u);

    // Excluding the playing clip's neighbourhood skips those frames.
    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -1.0f}, core::Vec2{0.0f, -1.0f}, 0.25f, 0.0f, 10.0f);
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, SlowFrame, nullptr, Path, Query);
    const anim::MotionSearchResult Excluded = anim::SearchMotionDatabase(Database, Query, 0, 1.0f, 0.2f);
    const anim::MotionDatabaseFrame& Picked = Database.Frames[static_cast<usize>(Excluded.FrameIndex)];
    CHECK((Picked.ClipIndex != 0u || std::abs(Picked.TimeSec - 1.0f) > 0.2f));
    CHECK(Excluded.Cost >= Slow.Cost);

    // Same clips, same database, bit for bit.
    const anim::MotionDatabase Again = BuildWalkerDatabase(Skeleton, Clips);
    CHECK(Again.Features == Database.Features);
}

TEST_CASE("Motion matching past trajectory reads where the character came from", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Database =
        BuildWalkerDatabase(Skeleton, std::vector<WalkerClip>{WalkerClip{.SpeedMps = 1.0f}});
    auto Raw = [&](usize Frame, usize Column) {
        return Database.Row(Frame)[Column] * Database.Scale[Column] + Database.Offset[Column];
    };
    // A straight 1 m/s frame at 1 s came from 0.7 m behind (+Z); at the clip start the past stays at the first sample.
    const auto Walking = static_cast<usize>(anim::FindMotionFrame(Database, 0, 1.0f));
    const usize FarPastZ = anim::MotionFeaturePastPositionOffset + 5;
    CHECK(Raw(Walking, FarPastZ) == Approx(anim::MotionTrajectoryPastTimesSec.back()).margin(0.02f));
    CHECK(Raw(Walking, anim::MotionFeaturePastDirectionOffset + 5) == Approx(-1.0f).margin(1e-3f));
    CHECK(Raw(0, FarPastZ) == Approx(0.0f).margin(1e-3f));

    // Without a history the query copies the playing frame's own past.
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, Walking, nullptr, anim::MotionTrajectoryQuery{}, Query);
    for (usize Column = anim::MotionFeaturePastPositionOffset; Column < anim::MotionFeatureCount; ++Column) {
        CHECK(Query[Column] == Database.Row(Walking)[Column]);
    }

    // A history walked at 1 m/s facing -X (yaw +90 deg) reads the same past in the character frame, at 60 Hz and
    // 144 Hz.
    for (const f32 RateHz : {60.0f, 144.0f}) {
        anim::MotionRootHistory History;
        const f32 YawRad = std::numbers::pi_v<f32> * 0.5f;
        const auto Ticks = static_cast<i32>(RateHz * 1.5f);
        for (i32 Tick = 0; Tick <= Ticks; ++Tick) {
            const f32 TimeSec = static_cast<f32>(Tick) / RateHz;
            anim::RecordMotionRootHistory(
                History,
                core::Vec2{-TimeSec, 0.0f},
                YawRad,
                Tick == 0 ? 0.0f : 1.0f / RateHz
            );
        }
        // Samples stay about 1/60 s apart, so the 64 kept cover the whole past window.
        CHECK(History.Count >= 43u);
        anim::MotionTrajectoryQuery Path;
        anim::ReadMotionRootHistory(History, Path);
        REQUIRE(Path.HasPast);
        for (usize Point = 0; Point < anim::MotionTrajectoryPastTimesSec.size(); ++Point) {
            INFO("rate " << RateHz << " Hz, point " << Point);
            CHECK(Path.PastPositionsM[Point].x == Approx(0.0f).margin(1e-3f));
            CHECK(Path.PastPositionsM[Point].y == Approx(anim::MotionTrajectoryPastTimesSec[Point]).margin(0.01f));
            CHECK(Path.PastDirections[Point].y == Approx(-1.0f).margin(1e-4f));
        }
    }

    // Turning left (toward -X) at 1 rad/s while walking 1 m/s (a circle around -X): 0.7 s ago the character faced
    // 0.7 rad the other way and stood behind it on the inside of the circle (-X, its left).
    anim::MotionRootHistory Turning;
    for (i32 Tick = 0; Tick <= 90; ++Tick) {
        const f32 TimeSec = static_cast<f32>(Tick) / 60.0f;
        const core::Vec2 Position{std::cos(TimeSec) - 1.0f, -std::sin(TimeSec)};
        anim::RecordMotionRootHistory(Turning, Position, TimeSec, Tick == 0 ? 0.0f : 1.0f / 60.0f);
    }
    anim::MotionTrajectoryQuery Curve;
    anim::ReadMotionRootHistory(Turning, Curve);
    const f32 BackSec = anim::MotionTrajectoryPastTimesSec.back();
    CHECK(core::YawOfXz(Curve.PastDirections.back()) == Approx(-BackSec).margin(0.01f));
    CHECK(Curve.PastPositionsM.back().x < -0.1f);
    CHECK(glm::length(Curve.PastPositionsM.back()) == Approx(2.0f * std::sin(BackSec * 0.5f)).margin(0.01f));

    // A fresh history (one sample) reads as standing there.
    anim::MotionRootHistory Fresh;
    anim::RecordMotionRootHistory(Fresh, core::Vec2{3.0f, 4.0f}, 1.0f, 0.0f);
    anim::MotionTrajectoryQuery Standing;
    anim::ReadMotionRootHistory(Fresh, Standing);
    CHECK(Standing.HasPast);
    CHECK(glm::length(Standing.PastPositionsM.back()) == Approx(0.0f).margin(1e-5f));
}

TEST_CASE("Motion database playback variants play clips faster with longer strides", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const std::vector<WalkerClip> Clips{
        WalkerClip{.SpeedMps = 1.0f},
        WalkerClip{.SpeedMps = 1.0f, .TurnRateRadPerSec = 0.5f},
    };
    const std::vector<anim::MotionPlaybackVariant> Variants{
        anim::MotionPlaybackVariant{},
        anim::MotionPlaybackVariant{.TimeScale = 1.5f, .SpeedScale = 2.25f},
    };
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, Clips, Variants);
    // Source-major: clip 0 plain, clip 0 fast, clip 1 plain, clip 1 fast.
    REQUIRE(Database.Clips.size() == 4u);
    CHECK(Database.Clips[1].SourceIndex == 0u);
    CHECK(Database.Clips[1].Variant == Variants[1]);
    CHECK(Database.Clips[2].SourceIndex == 1u);
    // The fast variant runs through the 4 s clip in 2.67 s, so it keeps fewer searchable frames: 0 .. 1.67 s
    // of play, whose frame times are clip times (1.5 clip seconds per second).
    usize FastFrames = 0;
    f32 LastFastTimeSec = 0.0f;
    for (const anim::MotionDatabaseFrame& Frame : Database.Frames) {
        if (Frame.ClipIndex == 1u) {
            ++FastFrames;
            LastFastTimeSec = Frame.TimeSec;
        }
    }
    CHECK(FastFrames == 51u);
    CHECK(LastFastTimeSec == Approx(2.5f).margin(1e-4f));

    auto Raw = [&](i64 Frame, usize Column) {
        return Database.Row(static_cast<usize>(Frame))[Column] * Database.Scale[Column] + Database.Offset[Column];
    };
    const usize FarZ = anim::MotionFeatureTrajectoryPositionOffset + 5;
    const usize HipsZ = anim::MotionFeatureHipsVelocityOffset + 2;
    const i64 Plain = anim::FindMotionFrame(Database, 0, 1.0f);
    const i64 Fast = anim::FindMotionFrame(Database, 1, 1.0f);
    // 1 m/s played at SpeedScale 2.25: 2.25 m/s, and 2.25 m ahead after 1 s.
    CHECK(Raw(Plain, HipsZ) == Approx(-1.0f).margin(1e-3f));
    CHECK(Raw(Fast, HipsZ) == Approx(-2.25f).margin(1e-2f));
    CHECK(Raw(Fast, FarZ) == Approx(-2.25f).margin(1e-2f));
    // The turning clip turns 1.5x faster: 0.75 rad left (toward -X) after 1 s instead of 0.5.
    const usize FarDirectionX = anim::MotionFeatureTrajectoryDirectionOffset + 4;
    const i64 FastTurn = anim::FindMotionFrame(Database, 3, 1.0f);
    CHECK(Raw(FastTurn, FarDirectionX) == Approx(-std::sin(0.75f)).margin(1e-3f));

    // A 2.25 m/s request picks the fast variant.
    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.25f}, core::Vec2{0.0f, -2.25f}, 0.25f, 0.0f, 10.0f);
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, static_cast<usize>(Fast), nullptr, Path, Query);
    const anim::MotionSearchResult Best = anim::SearchMotionDatabase(Database, Query);
    REQUIRE(Best.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(Best.FrameIndex)].ClipIndex == 1u);

    // No variants = each clip as recorded.
    CHECK(BuildWalkerDatabase(Skeleton, Clips).Clips.size() == 2u);
}

TEST_CASE("Motion search keeps the first of frames that cost the same", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    // The same clip twice: the two frames at 1 s have the same features, as a mirrored clip and its source have for a
    // query that is its own mirror image.
    const std::vector<WalkerClip> Clips{WalkerClip{.SpeedMps = 1.0f}, WalkerClip{.SpeedMps = 1.0f}};
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, Clips);
    const auto First = static_cast<usize>(anim::FindMotionFrame(Database, 0, 1.0f));
    const auto Second = static_cast<usize>(anim::FindMotionFrame(Database, 1, 1.0f));
    REQUIRE(First < Second);
    // The query sits a little off both frames; the second frame is moved toward it by Share of that distance.
    constexpr usize Column = anim::MotionFeatureHipsVelocityOffset;
    constexpr f32 OffsetM = 0.01f;
    std::array<f32, anim::MotionFeatureCount> Query{};
    std::ranges::copy(Database.Row(First), Query.begin());
    Query[Column] += OffsetM;
    const auto SearchWithSecondMoved = [&](f32 Share) {
        anim::MotionDatabase Moved = Database;
        Moved.Features[(Second * anim::MotionFeatureCount) + Column] += Share * OffsetM;
        return anim::SearchMotionDatabase(Moved, Query).FrameIndex;
    };
    // The second frame cheaper only by rounding (a few millionths of the cost): the first stays, whatever the last
    // bits of the costs say on this machine.
    CHECK(SearchWithSecondMoved(1.0e-6f) == static_cast<i64>(First));
    // A real difference picks the cheaper frame.
    CHECK(SearchWithSecondMoved(0.1f) == static_cast<i64>(Second));
    CHECK(SearchWithSecondMoved(-0.1f) == static_cast<i64>(First));
}

TEST_CASE("Motion database root path filters out the gait sway and labels running frames", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Database = BuildWalkerDatabase(
        Skeleton,
        {WalkerClip{.SpeedMps = 1.0f, .SwayM = 0.05f}, WalkerClip{.SpeedMps = 2.5f, .Hops = true}}
    );
    REQUIRE(Database.SourceRoots.size() == 2u);
    REQUIRE(Database.FrameRunning.size() == Database.Frames.size());

    // The hips sway 5 cm to each side; the root the body is placed by keeps to the line (edges excluded).
    const std::vector<anim::MotionRoot>& Roots = Database.SourceRoots[0];
    REQUIRE(Roots.size() > 60u);
    f32 WidestSwayM = 0.0f;
    for (usize Sample = 15; Sample + 15 < Roots.size(); ++Sample) {
        WidestSwayM = std::max(WidestSwayM, std::abs(Roots[Sample].PositionM.x));
    }
    CHECK(WidestSwayM < 0.02f);
    // Sampling between rows interpolates the stored path.
    const anim::MotionRoot Between = anim::SampleMotionRoot(Database, 0, 1.01f);
    CHECK(Between.PositionM.z == Approx(-1.01f).margin(0.02f));

    // Walking frames keep a foot down; the hopping clip has both feet in the air every stride.
    bool AnyWalkRunning = false;
    bool AnyHopRunning = false;
    for (usize Frame = 0; Frame < Database.Frames.size(); ++Frame) {
        const bool Running = Database.FrameRunning[Frame] != 0;
        if (Database.Frames[Frame].ClipIndex == 0) {
            AnyWalkRunning = AnyWalkRunning || Running;
        } else {
            AnyHopRunning = AnyHopRunning || Running;
        }
    }
    CHECK_FALSE(AnyWalkRunning);
    CHECK(AnyHopRunning);

    // A path between the two speeds: the wanted gait decides which clip plays.
    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -1.7f}, core::Vec2{0.0f, -1.7f}, 0.25f, 0.0f, 0.3f);
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, 10, nullptr, Path, Query);
    const anim::MotionSearchResult Walk = anim::SearchMotionDatabase(
        Database,
        Query,
        -1,
        0.0f,
        0.0f,
        anim::MotionGaitQuery{.Running = 0, .MismatchCost = 100.0f}
    );
    const anim::MotionSearchResult Run = anim::SearchMotionDatabase(
        Database,
        Query,
        -1,
        0.0f,
        0.0f,
        anim::MotionGaitQuery{.Running = 1, .MismatchCost = 100.0f}
    );
    REQUIRE(Walk.FrameIndex >= 0);
    REQUIRE(Run.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(Walk.FrameIndex)].ClipIndex == 0u);
    CHECK(Database.FrameRunning[static_cast<usize>(Run.FrameIndex)] == 1u);
    CHECK(
        Run.Cost ==
        Approx(
            anim::MotionFrameCost(
                Database,
                Query,
                static_cast<usize>(Run.FrameIndex),
                anim::MotionGaitQuery{.Running = 1, .MismatchCost = 100.0f}
            )
        )
    );

    // The cost split by feature group adds up to the frame cost; a walk frame asked to run carries the gait penalty.
    const anim::MotionGaitQuery WantRun{.Running = 1, .MismatchCost = 100.0f};
    const anim::MotionCostBreakdown RunParts =
        anim::MotionFrameCostBreakdown(Database, Query, static_cast<usize>(Run.FrameIndex), WantRun);
    CHECK(RunParts.Total() == Approx(Run.Cost));
    CHECK(RunParts.GaitMismatch == 0.0f);
    const anim::MotionCostBreakdown WalkParts =
        anim::MotionFrameCostBreakdown(Database, Query, static_cast<usize>(Walk.FrameIndex), WantRun);
    CHECK(WalkParts.GaitMismatch == 100.0f);
    CHECK(
        WalkParts.Total() ==
        Approx(anim::MotionFrameCost(Database, Query, static_cast<usize>(Walk.FrameIndex), WantRun))
    );
    for (const f32 Part :
         {WalkParts.FootPosition,
          WalkParts.FootVelocity,
          WalkParts.HipsVelocity,
          WalkParts.TrajectoryPosition,
          WalkParts.TrajectoryDirection,
          WalkParts.PastTrajectoryPosition,
          WalkParts.PastTrajectoryDirection}) {
        CHECK(Part >= 0.0f);
    }
    CHECK_FALSE(std::isfinite(anim::MotionFrameCostBreakdown(Database, Query, Database.Frames.size()).Total()));
}

TEST_CASE("Motion database gait by future speed and the clip end margin", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    // A slow walk, a fast walk (feet never both off the ground) and a slow hop (both feet leave the ground).
    const anim::MotionDatabase Database = BuildWalkerDatabase(
        Skeleton,
        {WalkerClip{.SpeedMps = 1.0f}, WalkerClip{.SpeedMps = 3.0f}, WalkerClip{.SpeedMps = 1.0f, .Hops = true}}
    );
    REQUIRE(Database.FrameEndSpeedMps.size() == Database.Frames.size());
    REQUIRE(Database.FrameRemainingSec.size() == Database.Frames.size());

    // Each frame's speed at the end of its future path is its clip's speed (away from the clip's end, where the
    // smoothed root path slows); the time left counts down to 0 at the last searchable frame of each clip.
    usize SlowHopRunningFrame = Database.Frames.size();
    for (usize Frame = 0; Frame < Database.Frames.size(); ++Frame) {
        const u32 Clip = Database.Frames[Frame].ClipIndex;
        if (Database.FrameRemainingSec[Frame] > 0.5f) {
            CHECK(Database.FrameEndSpeedMps[Frame] == Approx(Clip == 1u ? 3.0f : 1.0f).margin(0.05f));
        }
        const bool LastOfClip = Frame + 1 == Database.Frames.size() || Database.Frames[Frame + 1].ClipIndex != Clip;
        if (LastOfClip) {
            CHECK(Database.FrameRemainingSec[Frame] == 0.0f);
        } else {
            CHECK(
                Database.FrameRemainingSec[Frame] ==
                Approx(
                    Database.FrameRemainingSec[Frame + 1] +
                    (Database.Frames[Frame + 1].TimeSec - Database.Frames[Frame].TimeSec)
                )
            );
        }
        if (Clip == 2u && Database.FrameRunning[Frame] != 0 && SlowHopRunningFrame == Database.Frames.size()) {
            SlowHopRunningFrame = Frame;
        }
    }
    CHECK(Database.FrameRemainingSec[0] > 1.0f);
    REQUIRE(SlowHopRunningFrame < Database.Frames.size());

    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 0.0f, 0.3f);
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, 10, nullptr, Path, Query);
    const usize SlowWalkFrame = 20;
    REQUIRE(Database.Frames[SlowWalkFrame].ClipIndex == 0u);
    usize FastFrame = 0;
    while (Database.Frames[FastFrame].ClipIndex != 1u) {
        ++FastFrame;
    }
    FastFrame += 10;

    // Feet off the ground label running; by speed the fast walk runs and the slow hop walks, unless flight also runs.
    const anim::MotionGaitQuery ByFeet{.Running = 1, .MismatchCost = 100.0f};
    const anim::MotionGaitQuery BySpeed{.Running = 1, .MismatchCost = 100.0f, .RunSpeedMps = 2.0f};
    const anim::MotionGaitQuery BySpeedOrFlight{
        .Running = 1,
        .MismatchCost = 100.0f,
        .RunSpeedMps = 2.0f,
        .FlightAlsoRuns = true,
    };
    const auto GaitCost = [&](usize Frame, const anim::MotionGaitQuery& Gait) {
        return anim::MotionFrameCostBreakdown(Database, Query, Frame, Gait).GaitMismatch;
    };
    CHECK(GaitCost(FastFrame, ByFeet) == 100.0f);
    CHECK(GaitCost(FastFrame, BySpeed) == 0.0f);
    CHECK(GaitCost(SlowWalkFrame, BySpeed) == 100.0f);
    CHECK(GaitCost(SlowHopRunningFrame, ByFeet) == 0.0f);
    CHECK(GaitCost(SlowHopRunningFrame, BySpeed) == 100.0f);
    CHECK(GaitCost(SlowHopRunningFrame, BySpeedOrFlight) == 0.0f);

    // Frames too close to their clip's end are never picked.
    anim::MotionGaitQuery Late = BySpeed;
    Late.MinRemainingSec = 1.5f;
    const anim::MotionSearchResult Kept = anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, Late);
    REQUIRE(Kept.FrameIndex >= 0);
    CHECK(Database.FrameRemainingSec[static_cast<usize>(Kept.FrameIndex)] >= 1.5f);
    Late.MinRemainingSec = 100.0f;
    CHECK(anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, Late).FrameIndex == -1);

    // A source clip left out of this search is never picked: the best frame comes from another clip.
    const anim::MotionSearchResult Best = anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, BySpeed);
    REQUIRE(Best.FrameIndex >= 0);
    const auto SourceOf = [&](i64 Frame) {
        return Database.Clips[Database.Frames[static_cast<usize>(Frame)].ClipIndex].SourceIndex;
    };
    std::vector<u8> Excluded(3, 0);
    Excluded[SourceOf(Best.FrameIndex)] = 1;
    anim::MotionGaitQuery WithoutBest = BySpeed;
    WithoutBest.ExcludedSources = Excluded;
    const anim::MotionSearchResult Other = anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, WithoutBest);
    REQUIRE(Other.FrameIndex >= 0);
    CHECK(SourceOf(Other.FrameIndex) != SourceOf(Best.FrameIndex));
    std::ranges::fill(Excluded, u8{1});
    CHECK(anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, WithoutBest).FrameIndex == -1);
}

TEST_CASE("Removing the motion root puts the hips at the origin facing forward (-Z)", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    std::vector<anim::JointLocalTransform> Pose;
    SampleWalker(Skeleton, WalkerClip{.SpeedMps = 1.5f, .TurnRateRadPerSec = 1.2f}, 2.0f, Pose);
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning);
    const anim::MotionRoot Root = anim::ComputeMotionRoot(Model[1], core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(Root.YawRad == Approx(2.4f).margin(1e-4f));
    anim::RemoveMotionRoot(Skeleton, 1, Root, Model, Pose);
    anim::ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning);
    CHECK(Model[1][3].x == Approx(0.0f).margin(1e-4f));
    CHECK(Model[1][3].y == Approx(0.9f).margin(1e-4f));
    CHECK(Model[1][3].z == Approx(0.0f).margin(1e-4f));
    const anim::MotionRoot After = anim::ComputeMotionRoot(Model[1], core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(After.YawRad == Approx(0.0f).margin(1e-4f));
}

TEST_CASE("Animation graphs read motion_matching", "[anim][motionmatching]") {
    const core::Json Root = plana::test::ParseJsonText(
        R"({"motion_matching": {"clips": ["a/anim_X", "a/anim_Y"], "search_interval_sec": 0.2,
                                "trajectory_direction_weight": 2.0,
                                "root_follow_half_life_sec": 0.3, "root_pull_ratio": 0.25,
                                "max_root_yaw_offset_deg": 150, "gait_mismatch_cost": 5,
                                "run_speed_mps": 2.0, "predict_from_intent": true,
                                "phase_mismatch_cost": 3.0, "torso_lead_ratio": 0.4,
                                "gait_from_speed": true, "gait_flight_also_runs": true,
                                "min_remaining_sec": 0.3,
                                "turn_clips": ["a/anim_Y"], "turn_clip_min_deg": 120,
                                "max_torso_lead_deg": 30,
                                "variants": [{"time_scale": 1.3, "speed_scale": 1.8}]}})"
    );
    const core::Result<anim::AnimationGraph> Matched = anim::ParseAnimationGraph(Root);
    REQUIRE(Matched);
    const core::Result<anim::AnimationGraph> Empty = anim::ParseAnimationGraph(core::Json::MakeObject());
    REQUIRE(Empty);
    // The graph of Root with more motion_matching fields.
    const auto Patched = [&Root](std::string_view Fields) {
        core::Json Changed = Root;
        Changed.MergePatch(core::Json{{"motion_matching", plana::test::ParseJsonText(Fields)}});
        return anim::ParseAnimationGraph(Changed);
    };
    CHECK(Matched->MotionMatching.IsEnabled());
    CHECK(Matched->MotionMatching.Clips.size() == 2u);
    CHECK(Matched->MotionMatching.SearchIntervalSec == Approx(0.2f));
    CHECK(Matched->MotionMatching.Weights.TrajectoryDirectionWeight == Approx(2.0f));
    CHECK(Matched->MotionMatching.RootFollowHalfLifeSec == Approx(0.3f));
    CHECK(Matched->MotionMatching.RootPullRatio == Approx(0.25f));
    CHECK(Matched->MotionMatching.MaxRootYawOffsetDeg == Approx(150.0f));
    CHECK(Matched->MotionMatching.GaitMismatchCost == Approx(5.0f));
    CHECK(Matched->MotionMatching.RunSpeedMps == Approx(2.0f));
    CHECK(Matched->MotionMatching.PhaseMismatchCost == Approx(3.0f));
    CHECK(Matched->MotionMatching.TorsoLeadRatio == Approx(0.4f));
    CHECK(Matched->MotionMatching.MaxTorsoLeadDeg == Approx(30.0f));
    CHECK(Matched->MotionMatching.PredictFromIntent);
    CHECK(Matched->MotionMatching.GaitFromSpeed);
    CHECK(Matched->MotionMatching.GaitFlightAlsoRuns);
    CHECK(Matched->MotionMatching.MinRemainingSec == Approx(0.3f));
    CHECK_FALSE(Empty->MotionMatching.GaitFromSpeed);
    CHECK(Matched->MotionMatching.TurnClips == std::vector<std::string>{"a/anim_Y"});
    CHECK(Matched->MotionMatching.TurnClipMinDeg == Approx(120.0f));
    CHECK_FALSE(Empty->MotionMatching.PredictFromIntent);
    REQUIRE(Matched->MotionMatching.Variants.size() == 1u);
    CHECK(Matched->MotionMatching.Variants[0].TimeScale == Approx(1.3f));
    CHECK(Matched->MotionMatching.Variants[0].SpeedScale == Approx(1.8f));
    CHECK_FALSE(Empty->MotionMatching.IsEnabled());

    CHECK_FALSE(Patched(R"({"search_interval_sec": -1})"));
    const core::Result<anim::AnimationGraph> Costly = Patched(R"({"min_cost_improvement": 0.5})");
    REQUIRE(Costly);
    CHECK(Costly->MotionMatching.MinCostImprovement == Approx(0.5f));
    const core::Result<anim::AnimationGraph> SlowArms = Patched(R"({"upper_body_jump_half_life_sec": 0.2})");
    REQUIRE(SlowArms);
    CHECK(SlowArms->MotionMatching.UpperBodyJumpHalfLifeSec == Approx(0.2f));
    const core::Result<anim::AnimationGraph> HybridGraph = Patched(
        R"({"steady_gait_blend": true, "steady_gait_hold_sec": 0.5, "steady_gait_turn_deg": 15,
            "steady_gait_root_offset_m": 0.08})"
    );
    REQUIRE(HybridGraph);
    const anim::MotionMatchingDescription& Hybrid = HybridGraph->MotionMatching;
    CHECK(Hybrid.SteadyGaitBlend);
    CHECK(Hybrid.SteadyGaitHoldSec == Approx(0.5f));
    CHECK(Hybrid.SteadyGaitTurnDeg == Approx(15.0f));
    CHECK(Hybrid.SteadyGaitRootOffsetM == Approx(0.08f));
    CHECK_FALSE(Empty->MotionMatching.SteadyGaitBlend);
    CHECK(Hybrid.Clips.size() == 2u);
    CHECK(Hybrid.Variants.size() == 1u);
    CHECK_FALSE(Patched(R"({"variants": [{"time_scale": 0}]})"));
    CHECK_FALSE(Patched(R"({"root_pull_ratio": -0.5})"));
    CHECK_FALSE(Patched(R"({"min_remaining_sec": -0.1})"));
    // A turn clip searched only while turning must also be a clip of the database.
    CHECK_FALSE(Patched(R"({"turn_clips": ["a/anim_Z"]})"));
    CHECK_FALSE(Patched(R"({"turn_clip_min_deg": -10})"));
}

TEST_CASE("Animation graph locomotion notifies read the foot they belong to", "[anim][motionmatching]") {
    std::string Error;
    const core::Result<anim::AnimationGraph> Graph = anim::ParseAnimationGraph(
        plana::test::ParseJsonText(
            R"({"locomotion_notifies": [
        {"event": "FootstepLeft", "phase": 0.05, "foot": "left"},
        {"event": "Breath", "phase": 0.5}
    ]})"
        )
    );
    REQUIRE(Graph);
    REQUIRE(Graph->LocomotionNotifies.size() == 2u);
    CHECK(Graph->LocomotionNotifies[0].Foot == anim::AnimationNotifyFoot::Left);
    CHECK(Graph->LocomotionNotifies[1].Foot == anim::AnimationNotifyFoot::None);

    // The message of a refused graph, so each case can check which key it names.
    const auto RejectMessage = [](std::string_view Text) {
        const core::Result<anim::AnimationGraph> Loaded = anim::ParseAnimationGraph(plana::test::ParseJsonText(Text));
        CHECK_FALSE(Loaded);
        return Loaded ? std::string() : Loaded.error().Message;
    };
    Error = RejectMessage(
        R"({"locomotion_notifies": [
        {"event": "FootstepLeft", "phase": 0.05, "foot": "middle"}
    ]})"
    );
    CHECK(Error.find("foot") != std::string::npos);

    // A misspelled key is an error naming its path, not a silently ignored setting.
    Error = RejectMessage(
        R"({"states": {"Jumping": {
        "clip": "engine://a/jump", "loopping": true
    }}})"
    );
    CHECK(Error.find("states.Jumping") != std::string::npos);
    CHECK(Error.find("'loopping'") != std::string::npos);

    // A clip key without its content root never loads: the state would play nothing.
    Error = RejectMessage(
        R"({"states": {"Jumping": {
        "clip": "engine://a/jump", "moving_clips": ["engine://a/jump_run", "a/jump_run_mirror"]
    }}})"
    );
    CHECK(Error.find("moving_clips") != std::string::npos);
    Error = RejectMessage(R"({"states": {"Jumping": {"clip": "a/jump"}}})");
    CHECK(Error.find("engine://") != std::string::npos);

    // Air and landing clips: each refused setting names its key.
    const auto JumpingError = [&](std::string_view Fields) {
        return RejectMessage(
            std::string(R"({"states": {"Jumping": {"clip": "engine://a/jump", )") + std::string(Fields) + "}}}"
        );
    };
    CHECK(JumpingError(R"("air_clip": "a/air")").find("air_clip") != std::string::npos);
    CHECK(JumpingError(R"("land_clip": "a/land")").find("land_clip") != std::string::npos);
    CHECK(
        JumpingError(R"("air_clip": "engine://a/air", "air_start_sec": -1)").find("air_start_sec") != std::string::npos
    );
    CHECK(
        JumpingError(R"("air_clip": "engine://a/air", "air_blend_sec": 0)").find("air_blend_sec") != std::string::npos
    );
    CHECK(
        JumpingError(R"("air_clip": "engine://a/air", "air_fall_speed_mps": 0)").find("air_rise_speed_mps") !=
        std::string::npos
    );
    CHECK(
        JumpingError(R"("air_clip": "engine://a/air", "air_rise_speed_mps": 0)").find("air_rise_speed_mps") !=
        std::string::npos
    );
    CHECK(
        JumpingError(R"("land_clip": "engine://a/land", "land_contact_sec": -0.1)").find("land_contact_sec") !=
        std::string::npos
    );
    CHECK(
        JumpingError(R"("land_clip": "engine://a/land", "land_blend_out_sec": 0)").find("land_blend_out_sec") !=
        std::string::npos
    );
    // One air or landing clip for each moving clip, and only beside the standing one.
    CHECK(
        JumpingError(R"("moving_clips": ["engine://a/run"], "moving_air_clips": ["engine://a/run_air"])")
            .find("moving_air_clips") != std::string::npos
    );
    CHECK(
        JumpingError(
            R"("moving_clips": ["engine://a/run"], "land_clip": "engine://a/land",
               "moving_land_clips": ["engine://a/run_land", "engine://a/run_land_2"])"
        )
            .find("moving_land_clips") != std::string::npos
    );
    CHECK(
        JumpingError(
            R"("moving_clips": ["engine://a/run"], "air_clip": "engine://a/air", "moving_air_clips": ["a/run_air"])"
        )
            .find("moving_air_clips") != std::string::npos
    );
    CHECK(
        JumpingError(
            R"("moving_clips": ["engine://a/run"], "land_clip": "engine://a/land", "moving_land_clips": ["a/run_land"])"
        )
            .find("moving_land_clips") != std::string::npos
    );

    CHECK(RejectMessage(R"({"states": {"Roll": {"clip": "engine://a/roll", "on_finish": "Grounded"}}})")
              .contains("states.Roll.on_finish"));
    CHECK(RejectMessage(R"({"states": {"Roll": {"clip": "engine://a/roll", "enter_half_life_sec": -1}}})")
              .contains("states.Roll.enter_half_life_sec"));
    const core::Result<anim::AnimationGraph> Chained = anim::ParseAnimationGraph(
        plana::test::ParseJsonText(
            R"({"states": {"Roll": {"clip": "engine://a/roll", "on_finish": "Sit", "enter_half_life_sec": 0.03},
                       "Sit": {"clip": "engine://a/sit", "looping": true}}})"
        )
    );
    REQUIRE(Chained);
    CHECK(Chained->StateClips.at("Roll").OnFinishState == "Sit");
    CHECK(Chained->StateClips.at("Roll").EnterHalfLifeSec == Approx(0.03f));
    CHECK(Chained->StateClips.at("Sit").EnterHalfLifeSec == 0.0f);

    // Accepted air and landing clips.
    const core::Result<anim::AnimationGraph> Jumps = anim::ParseAnimationGraph(
        plana::test::ParseJsonText(
            R"({"states": {"Jumping": {
        "clip": "engine://a/jump", "moving_clips": ["engine://a/run"],
        "air_clip": "engine://a/air", "moving_air_clips": ["engine://a/run_air"], "air_start_sec": 0.1,
        "air_blend_sec": 0.2, "air_rise_speed_mps": 4, "air_fall_speed_mps": 7,
        "land_clip": "engine://a/land", "moving_land_clips": ["engine://a/run_land"], "land_contact_sec": 0.05,
        "land_blend_out_sec": 0.3
    }}})"
        )
    );
    REQUIRE(Jumps);
    const anim::AnimationStateClipDescription& Jumping = Jumps->StateClips.at("Jumping");
    CHECK(Jumping.AirClipPath == "engine://a/air");
    CHECK(Jumping.MovingAirClips == std::vector<std::string>{"engine://a/run_air"});
    CHECK(Jumping.AirStartSec == Approx(0.1f));
    CHECK(Jumping.AirBlendSec == Approx(0.2f));
    CHECK(Jumping.AirRiseSpeedMps == Approx(4.0f));
    CHECK(Jumping.AirFallSpeedMps == Approx(7.0f));
    CHECK(Jumping.LandClipPath == "engine://a/land");
    CHECK(Jumping.MovingLandClips == std::vector<std::string>{"engine://a/run_land"});
    CHECK(Jumping.LandContactSec == Approx(0.05f));
    CHECK(Jumping.LandBlendOutSec == Approx(0.3f));
}

#if defined(PLANA_TEST_CONTENT_DIR)

namespace {

struct MatchedWalk {
    bool Active = false;
    u32 JumpCount = 0;
    u32 DatabaseFrames = 0;
    // Mean horizontal world speed of the lower foot while the capsule walks steadily (foot skate).
    f32 SteadyFootSkateMps = 0.0f;
    // Footstep notifies fired by foot touchdowns (motion matching has no cycle phase).
    u32 LeftFootsteps = 0;
    u32 RightFootsteps = 0;
    // Largest turn of the upper chest's facing against the hips' (model space, about +Y), in radians.
    f32 MaxTorsoTwistRad = 0.0f;
    // Hybrid profiles: ticks the blend space played while setting off (first quarter second, shorter than the steady
    // hold), walking straight before the turn (2 to 3 s) and stopping (6.6 s on), and how often the source switched.
    i32 StartBlendTicks = 0;
    i32 StraightBlendTicks = 0;
    i32 StopBlendTicks = 0;
    u32 SourceSwitchCount = 0;
    std::vector<core::Mat4> FinalModel;
};

// The standard animation skeleton with a motion matching graph (the basic one by default): the capsule
// speeds up to 1.0 m/s, walks, turns 90 degrees left, walks on and stops. Foot lock and stride warping stay off so the
// raw matched pose is measured. GraphPatch holds fields of that graph.
MatchedWalk RunMatchedWalk(const char* GraphPatch = nullptr, std::string_view Graph = test::BasicMotionMatchingGraph) {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    anim::AnimationEngine Animation;
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
    if (GraphPatch != nullptr) {
        REQUIRE(
            test::LoadPatchedGraph(Animation.GetAnimationGraphs(), Vfs, Graph, plana::test::ParseJsonText(GraphPatch))
        );
    }

    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Entity = World.Spawn("Mannequin");
    World.AddOrReplace<world::TransformComponent>(Entity);
    World.AddOrReplace<world::MeshComponent>(Entity);
    auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph = core::AnimationGraphPath(Graph);

    const f32 DeltaSec = 1.0f / 60.0f;
    const i32 Ticks = 480;
    // Inside the walking speed the database covers (the 100STYLE forward walk is about 0.9 m/s): motion matching
    // plays clips at their own speed, so a faster capsule needs stride warping to keep the feet planted.
    const f32 WalkMps = 1.0f;
    core::Vec3 Position{0.0f, 0.0f, 0.0f};
    f32 YawRad = 0.0f;
    MatchedWalk Result;
    f32 SkateSum = 0.0f;
    i32 SkateSamples = 0;
    core::Vec3 PreviousLeft{0.0f};
    core::Vec3 PreviousRight{0.0f};
    bool PreviousLeftLower = false;
    bool HasPreviousFoot = false;
    for (i32 Tick = 0; Tick < Ticks; ++Tick) {
        const f32 TimeSec = static_cast<f32>(Tick) * DeltaSec;
        f32 Speed = WalkMps;
        if (TimeSec < 1.0f) {
            Speed = WalkMps * TimeSec;
        } else if (TimeSec > 6.5f) {
            Speed = std::max(0.0f, WalkMps * (7.3f - TimeSec) / 0.8f);
        }
        const f32 TurnRate = (TimeSec > 3.0f && TimeSec < 4.0f) ? std::numbers::pi_v<f32> * 0.5f : 0.0f;
        YawRad += TurnRate * DeltaSec;
        const core::Quat Rotation = glm::angleAxis(YawRad, core::Axis::Up);
        Position += Rotation * (core::Axis::Forward * (Speed * DeltaSec));
        auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        Transform->Position = core::WorldPosition64{Position.x, Position.y, Position.z};
        Transform->Rotation = Rotation;
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Entity);
        // [x, z] in the character frame: forward is -Z.
        Motion.LocalMoveVelocityMps = core::Vec2{0.0f, -Speed};
        Motion.LocalMoveInput = core::Vec2{0.0f, TimeSec < 6.5f ? -1.0f : 0.0f};
        Motion.LocomotionSpeedMps = Speed;
        World.ClearMessages();
        test::RunAnimationTick(Animation, World, Assets, Jobs, DeltaSec);
        for (const anim::AnimationNotifyMessage& Event : World.ReadMessages<anim::AnimationNotifyMessage>()) {
            Result.LeftFootsteps += Event.EventName == "FootstepLeft" ? 1u : 0u;
            Result.RightFootsteps += Event.EventName == "FootstepRight" ? 1u : 0u;
        }
        if (World.TryGet<anim::AnimatorRuntimeComponent>(Entity)->MotionMatching.SteadyGaitBlend) {
            Result.StartBlendTicks += TimeSec < 0.25f ? 1 : 0;
            Result.StraightBlendTicks += (TimeSec > 2.0f && TimeSec < 3.0f) ? 1 : 0;
            Result.StopBlendTicks += (TimeSec > 6.6f && TimeSec < 7.3f) ? 1 : 0;
        }

        const auto Model = plana::anim::FindModelSpaceMatrices(World, Entity);
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(World, Entity);
        REQUIRE(Avatar != nullptr);
        REQUIRE_FALSE(Model.empty());
        for (const core::Mat4& Matrix : Model) {
            REQUIRE(std::isfinite(Matrix[3].x));
            REQUIRE(std::isfinite(Matrix[3].z));
        }
        const i32 Hips = Avatar->FindJointIndex(asset::HumanoidBoneId::Hips);
        const i32 UpperChest = Avatar->FindJointIndex(asset::HumanoidBoneId::UpperChest);
        REQUIRE(Hips >= 0);
        REQUIRE(UpperChest >= 0);
        const core::Vec3 HipsForward = core::Mat3(Model[static_cast<usize>(Hips)]) * core::Axis::Forward;
        const core::Vec3 ChestForward = core::Mat3(Model[static_cast<usize>(UpperChest)]) * core::Axis::Forward;
        Result.MaxTorsoTwistRad = std::max(
            Result.MaxTorsoTwistRad,
            std::abs(core::WrapSignedRad(core::YawOf(ChestForward) - core::YawOf(HipsForward)))
        );
        const i32 LeftFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftFoot);
        const i32 RightFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
        REQUIRE(LeftFoot >= 0);
        REQUIRE(RightFoot >= 0);
        const core::Vec3 Left = Position + Rotation * core::Vec3{Model[static_cast<usize>(LeftFoot)][3]};
        const core::Vec3 Right = Position + Rotation * core::Vec3{Model[static_cast<usize>(RightFoot)][3]};
        // The lower foot carries the weight; a tick where the other foot becomes the lower one is a step, not a
        // slide, so only ticks where the same foot stays lower count.
        const bool LeftLower = Left.y < Right.y;
        const bool Steady = (TimeSec > 1.8f && TimeSec < 2.9f) || (TimeSec > 4.8f && TimeSec < 6.4f);
        if (Steady && HasPreviousFoot && LeftLower == PreviousLeftLower) {
            const core::Vec3 Delta = LeftLower ? Left - PreviousLeft : Right - PreviousRight;
            SkateSum += glm::length(core::Vec2{Delta.x, Delta.z}) / DeltaSec;
            ++SkateSamples;
        }
        PreviousLeft = Left;
        PreviousRight = Right;
        PreviousLeftLower = LeftLower;
        HasPreviousFoot = true;
    }
    const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Entity);
    Result.Active = Run->MotionMatching.Active;
    Result.JumpCount = Run->MotionMatching.JumpCount;
    Result.SourceSwitchCount = Run->MotionMatching.SourceSwitchCount;
    const core::Json Inspect = Animation.InspectEntity(World, Entity);
    Result.DatabaseFrames = Inspect["motion_matching"]["database_frames"].AsU32().value_or(0u);
    // The last search reports the cost parts of the best other frame.
    const core::Json& BestCosts = Inspect["motion_matching"]["last_search"]["best"];
    REQUIRE(BestCosts.IsObject());
    CHECK(BestCosts["total"].AsF32().value_or(-1.0f) >= 0.0f);
    // anim.trajectory predicted the path the capsule stops along, and the last search of anim.motion_matching matched
    // it; Inspect shows both.
    CHECK(Run->Trajectory.Predicted);
    CHECK(Run->MotionMatching.CurrentFrame >= 0);
    CHECK_FALSE(Run->MotionMatching.JumpPending);
    const core::Json& Matching = Inspect["motion_matching"];
    CHECK(Matching["trajectory"]["positions_m"].Size() == 3u);
    CHECK(Matching["last_query"]["directions"].Size() == 3u);
    // anim.pose handed the adjustments its contract, without them reading which source played.
    CHECK(Run->PoseOutput.CapturedTurnLean == Run->MotionMatching.Active);
    CHECK(Run->PoseOutput.PoseJumpCount == Run->MotionMatching.JumpCount + Run->MotionMatching.SourceSwitchCount);
    CHECK(Inspect["pose_output"].Contains("captured_turn_lean"));
    Result.SteadyFootSkateMps = SkateSum / static_cast<f32>(std::max(1, SkateSamples));
    const auto Model = plana::anim::FindModelSpaceMatrices(World, Entity);
    Result.FinalModel.assign(Model.begin(), Model.end());
    return Result;
}

}  // namespace

TEST_CASE(
    "Standard animation skeleton: motion matching walks, turns and stops on the capsule's path",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const MatchedWalk First = RunMatchedWalk();
    const MatchedWalk Second = RunMatchedWalk();

    INFO(
        "database frames " << First.DatabaseFrames << ", jumps " << First.JumpCount << ", foot skate "
                           << First.SteadyFootSkateMps << " m/s"
    );
    CHECK(First.Active);
    CHECK(First.DatabaseFrames > 3000u);
    // It searches every 0.1 s (80 searches in 8 s): some jumps happen, but most searches keep the clip playing.
    CHECK(First.JumpCount >= 2u);
    CHECK(First.JumpCount <= 50u);
    // A planted foot barely moves: half or less of the 1.0 m/s the capsule travels.
    CHECK(First.SteadyFootSkateMps < 0.5f);
    // About 6 s of walking at about one step per 0.55 s: each foot steps several times, the two feet in turn.
    INFO("footsteps left " << First.LeftFootsteps << ", right " << First.RightFootsteps);
    CHECK(First.LeftFootsteps >= 3u);
    CHECK(First.RightFootsteps >= 3u);
    CHECK(First.LeftFootsteps <= First.RightFootsteps + 1u);
    CHECK(First.RightFootsteps <= First.LeftFootsteps + 1u);

    // Same inputs, same pose.
    REQUIRE(First.FinalModel.size() == Second.FinalModel.size());
    for (usize Joint = 0; Joint < First.FinalModel.size(); ++Joint) {
        CHECK(First.FinalModel[Joint] == Second.FinalModel[Joint]);
    }
}

TEST_CASE(
    "Standard animation skeleton: motion matching with root follow and input prediction keeps the feet planted",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr const char* Patch = R"({"motion_matching": {
        "root_follow_half_life_sec": 0.3, "root_yaw_follow_half_life_sec": 0.3, "max_root_offset_m": 0.6,
        "max_root_yaw_offset_deg": 150, "root_pull_ratio": 0.25, "predict_from_intent": true,
        "gait_mismatch_cost": 5}})";
    const MatchedWalk First = RunMatchedWalk(Patch);
    const MatchedWalk Second = RunMatchedWalk(Patch);
    INFO("jumps " << First.JumpCount << ", foot skate " << First.SteadyFootSkateMps << " m/s");
    CHECK(First.Active);
    CHECK(First.JumpCount >= 2u);
    // The shown root moves with the clip, so the planted foot moves less than without root follow (see above).
    CHECK(First.SteadyFootSkateMps < 0.5f);
    REQUIRE(First.FinalModel.size() == Second.FinalModel.size());
    for (usize Joint = 0; Joint < First.FinalModel.size(); ++Joint) {
        CHECK(First.FinalModel[Joint] == Second.FinalModel[Joint]);
    }
}

TEST_CASE(
    "Standard animation skeleton: with torso lead the upper body turns ahead of the legs, which keep their steps",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr const char* Together = R"({"motion_matching": {
        "root_follow_half_life_sec": 0.3, "root_yaw_follow_half_life_sec": 0.3, "max_root_offset_m": 0.6,
        "max_root_yaw_offset_deg": 150, "root_pull_ratio": 0.25, "predict_from_intent": true}})";
    constexpr const char* Leading = R"({"motion_matching": {
        "root_follow_half_life_sec": 0.3, "root_yaw_follow_half_life_sec": 0.3, "max_root_offset_m": 0.6,
        "max_root_yaw_offset_deg": 150, "root_pull_ratio": 0.25, "predict_from_intent": true,
        "torso_lead_ratio": 1.0, "max_torso_lead_deg": 30}})";
    const MatchedWalk Plain = RunMatchedWalk(Together);
    const MatchedWalk Lead = RunMatchedWalk(Leading);
    INFO("torso twist plain " << Plain.MaxTorsoTwistRad << " rad, with lead " << Lead.MaxTorsoTwistRad << " rad");
    // The turn leaves the shown body behind the capsule's facing: the upper body turns part of that back on top of
    // the clip's own twist, never more than the limit.
    CHECK(Lead.MaxTorsoTwistRad > Plain.MaxTorsoTwistRad + glm::radians(2.0f));
    CHECK(Lead.MaxTorsoTwistRad < Plain.MaxTorsoTwistRad + glm::radians(30.0f) + 1e-3f);
    // Only the spine turns: the search and the legs are the same.
    CHECK(Lead.JumpCount == Plain.JumpCount);
    CHECK(Lead.SteadyFootSkateMps == Approx(Plain.SteadyFootSkateMps).margin(1e-5));
}

TEST_CASE(
    "Hybrid locomotion: the blend space plays the steady walk, motion matching the start and the stop",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const MatchedWalk First = RunMatchedWalk(nullptr, test::HybridGraph);
    const MatchedWalk Second = RunMatchedWalk(nullptr, test::HybridGraph);
    INFO(
        "blend ticks: start " << First.StartBlendTicks << ", straight " << First.StraightBlendTicks << ", stop "
                              << First.StopBlendTicks << "; switches " << First.SourceSwitchCount << ", foot skate "
                              << First.SteadyFootSkateMps << " m/s"
    );
    CHECK(First.StartBlendTicks == 0);
    CHECK(First.StraightBlendTicks > 30);
    CHECK(First.StopBlendTicks < 20);
    CHECK(First.SourceSwitchCount >= 2u);
    CHECK(First.SteadyFootSkateMps < 0.5f);
    CHECK(First.SourceSwitchCount == Second.SourceSwitchCount);
    REQUIRE(First.FinalModel.size() == Second.FinalModel.size());
    for (usize Joint = 0; Joint < First.FinalModel.size(); ++Joint) {
        CHECK(First.FinalModel[Joint] == Second.FinalModel[Joint]);
    }
}

TEST_CASE(
    "Standard animation skeleton: the 100STYLE motion capture database walks, turns and stops with planted feet",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const MatchedWalk First = RunMatchedWalk(nullptr, test::MotionMatchingGraph);
    const MatchedWalk Second = RunMatchedWalk(nullptr, test::MotionMatchingGraph);
    INFO(
        "database frames " << First.DatabaseFrames << ", jumps " << First.JumpCount << ", foot skate "
                           << First.SteadyFootSkateMps << " m/s"
    );
    CHECK(First.Active);
    CHECK(First.JumpCount >= 2u);
    CHECK(First.JumpCount <= 50u);
    // Raw clips at one playback speed rarely move exactly at the capsule's speed, and no stride warping makes up the
    // difference here, so the feet slide more than with the faster and slower playback copies.
    CHECK(First.SteadyFootSkateMps < 0.65f);
    REQUIRE(First.FinalModel.size() == Second.FinalModel.size());
    for (usize Joint = 0; Joint < First.FinalModel.size(); ++Joint) {
        CHECK(First.FinalModel[Joint] == Second.FinalModel[Joint]);
    }
}

TEST_CASE(
    "Standard animation skeleton: a motion matching run lands from a jump through the landing clip without a pop",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    anim::AnimationEngine Animation;
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Entity = World.Spawn("Mannequin");
    World.AddOrReplace<world::TransformComponent>(Entity);
    World.AddOrReplace<world::MeshComponent>(Entity);
    auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
        core::AnimationGraphPath(test::MotionMatchingGraph);

    // Runs at 4 m/s, jumps at 1.5 s (up at 4 m/s under 9.81 m/s^2, so 0.82 s in the air) and runs on after landing.
    const f32 DeltaSec = 1.0f / 60.0f;
    const f32 RunMps = 4.0f;
    const f32 JumpSec = 1.5f;
    const f32 JumpUpMps = 4.0f;
    const f32 GravityMps2 = 9.81f;
    const f32 AirSec = 2.0f * JumpUpMps / GravityMps2;
    f32 Distance = 0.0f;
    bool LandingPlayed = false;
    bool LandingEnded = false;
    f32 MaxHipsStepChangeM = 0.0f;
    core::Vec3 PreviousHips{0.0f};
    core::Vec3 PreviousHipsStep{0.0f};
    for (i32 Tick = 0; Tick < 240; ++Tick) {
        const f32 TimeSec = static_cast<f32>(Tick) * DeltaSec;
        const f32 Speed = std::min(TimeSec, 1.0f) * RunMps;
        Distance += Speed * DeltaSec;
        const f32 AirTimeSec = TimeSec - JumpSec;
        const bool InAir = AirTimeSec >= 0.0f && AirTimeSec < AirSec;
        const f32 HeightM = InAir ? AirTimeSec * (JumpUpMps - 0.5f * GravityMps2 * AirTimeSec) : 0.0f;
        auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        Transform->Position = core::WorldPosition64{0.0, HeightM, -Distance};
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, Entity);
        Motion.LocalMoveVelocityMps = core::Vec2{0.0f, -Speed};
        Motion.LocalMoveInput = core::Vec2{0.0f, -1.0f};
        Motion.LocomotionSpeedMps = Speed;
        Motion.OnGround = !InAir;
        Motion.Posture = InAir ? anim::LocomotionAnimationState::Jumping : anim::LocomotionAnimationState::Grounded;
        World.ClearMessages();
        test::RunAnimationTick(Animation, World, Assets, Jobs, DeltaSec);

        const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Entity);
        LandingPlayed = LandingPlayed || Run->LandingTimeSec >= 0.0f;
        LandingEnded = LandingEnded || (LandingPlayed && Run->LandingTimeSec < 0.0f);
        // The inspection names the landing clip laid over the pose while it plays, and none otherwise.
        const std::string LandingClip = Animation.InspectEntity(World, Entity).StringOr("landing_clip");
        CHECK(LandingClip.empty() == (Run->LandingTimeSec < 0.0f));
        const auto Model = plana::anim::FindModelSpaceMatrices(World, Entity);
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(World, Entity);
        REQUIRE(Avatar != nullptr);
        REQUIRE_FALSE(Model.empty());
        const i32 Hips = Avatar->FindJointIndex(asset::HumanoidBoneId::Hips);
        REQUIRE(Hips >= 0);
        // Hips in the world: the model-space pose carried by the character's travel and height, so the hips falling
        // on through touchdown (the legs taking the landing) reads as the one motion it is.
        const core::Vec3 HipsPosition =
            core::Vec3{Model[static_cast<usize>(Hips)][3]} + core::Vec3{0.0f, HeightM, -Distance};
        const core::Vec3 HipsStep = HipsPosition - PreviousHips;
        // From touchdown until the landing clip has faded: the hips' motion changes smoothly, never jumps in one tick.
        if (TimeSec > JumpSec + AirSec && Tick > 1) {
            MaxHipsStepChangeM = std::max(MaxHipsStepChangeM, glm::length(HipsStep - PreviousHipsStep));
        }
        PreviousHips = HipsPosition;
        PreviousHipsStep = HipsStep;
    }
    INFO("largest change of the hips' step after touchdown " << MaxHipsStepChangeM * 100.0f << " cm");
    CHECK(LandingPlayed);
    CHECK(LandingEnded);
    // About 2.5 cm; the landing clip counted twice when motion matching switched clips during it made a 10 cm pop.
    CHECK(MaxHipsStepChangeM < 0.05f);
}

#endif

TEST_CASE("Ground path prediction follows the mover's own rules", "[anim][motionmatching]") {
    const core::GroundMoveLimits Limits{
        .AccelerationMps2 = 3.5f,
        .DecelerationMps2 = 2.0f,
        .TurnRateRadPerSec = std::numbers::pi_v<f32>,
        .TurnFrictionPerSec = 3.0f,
        .FaceBeforeAccelerating = true,
    };
    // Walking ahead, asked to go left: the path bends round at walking pace instead of cutting the corner.
    const anim::MotionTrajectoryQuery Turn =
        anim::PredictGroundTrajectory(core::Vec2{0.0f, -1.25f}, core::Vec2{-1.0f, 0.0f}, 1.25f, Limits);
    CHECK(Turn.PositionsM[0].y < -0.25f);
    CHECK(Turn.PositionsM[2].x < -0.6f);
    CHECK(Turn.Directions[2].x < -0.95f);
    // Standing, asked to go back: it turns on the spot first, then walks off the other way.
    const anim::MotionTrajectoryQuery Pivot =
        anim::PredictGroundTrajectory(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, 1.0f}, 1.25f, Limits);
    CHECK(glm::length(Pivot.PositionsM[0]) < 0.05f);
    CHECK(Pivot.Directions[0].y > -0.6f);
    CHECK(Pivot.PositionsM[2].y > 0.05f);
}

TEST_CASE("Motion database labels standing, setting off and stopping from the root path", "[anim][motionmatching]") {
    // 1 s standing, 2 s walking at 1.2 m/s, 1 s standing, sampled at 30 Hz.
    constexpr f32 RateHz = 30.0f;
    std::vector<anim::MotionRoot> Roots;
    f32 Z = 0.0f;
    for (i32 Sample = 0; Sample < 120; ++Sample) {
        const f32 TimeSec = static_cast<f32>(Sample) / RateHz;
        if (TimeSec >= 1.0f && TimeSec < 3.0f) {
            Z += 1.2f / RateHz;
        }
        Roots.push_back(anim::MotionRoot{.PositionM = core::Vec3{0.0f, 0.0f, -Z}});
    }
    const std::vector<anim::MotionPhase> Phases = anim::LabelMotionPhases(Roots, RateHz, anim::MotionPhaseRules{});
    REQUIRE(Phases.size() == Roots.size());
    const auto At = [&](f32 TimeSec) {
        return Phases[static_cast<usize>(std::lround(TimeSec * RateHz))];
    };
    CHECK(At(0.5f) == anim::MotionPhase::Idle);
    CHECK(At(1.3f) == anim::MotionPhase::Starting);
    CHECK(At(2.0f) == anim::MotionPhase::Moving);
    CHECK(At(2.7f) == anim::MotionPhase::Stopping);
    CHECK(At(3.5f) == anim::MotionPhase::Idle);
    CHECK(anim::LabelMotionPhases(std::span<const anim::MotionRoot>{}, RateHz, anim::MotionPhaseRules{}).empty());

    // The wanted phase comes from the predicted path: standing, speeding up from rest, slowing to a stop, cruising.
    const auto Wanted = [](core::Vec2 Current, core::Vec2 Desired) {
        return anim::WantedMotionPhase(
            anim::PredictMotionTrajectory(Current, Desired, 0.25f, 0.0f, 0.3f),
            anim::MotionPhaseRules{}
        );
    };
    CHECK(Wanted(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, 0.0f}) == anim::MotionPhase::Idle);
    CHECK(Wanted(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, -1.5f}) == anim::MotionPhase::Starting);
    CHECK(Wanted(core::Vec2{0.0f, -1.5f}, core::Vec2{0.0f, 0.0f}) == anim::MotionPhase::Stopping);
    CHECK_FALSE(Wanted(core::Vec2{0.0f, -1.5f}, core::Vec2{0.0f, -1.5f}).has_value());

    // A database frame of another phase costs PhaseMismatchCost more (the walker clips walk from their first frame).
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, {WalkerClip{.SpeedMps = 1.0f}});
    REQUIRE(Database.FramePhases.size() == Database.Frames.size());
    CHECK(Database.FramePhases[20] == anim::MotionPhase::Moving);
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(
        Database,
        20,
        nullptr,
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -1.0f}, core::Vec2{0.0f, -1.0f}, 0.25f, 0.0f, 0.3f),
        Query
    );
    const f32 Plain = anim::MotionFrameCost(Database, Query, 20);
    const f32 Mismatched = anim::MotionFrameCost(
        Database,
        Query,
        20,
        anim::MotionGaitQuery{.Phase = anim::MotionPhase::Idle, .PhaseMismatchCost = 7.0f}
    );
    const f32 Matched = anim::MotionFrameCost(
        Database,
        Query,
        20,
        anim::MotionGaitQuery{.Phase = anim::MotionPhase::Moving, .PhaseMismatchCost = 7.0f}
    );
    CHECK(Mismatched == Approx(Plain + 7.0f));
    CHECK(Matched == Approx(Plain));
}
