#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "GameplayWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestValueOf.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/MotionMatching.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Angle.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobPool.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;

namespace {

asset::SkeletonAssetData MakeWalkerSkeleton() {
    asset::SkeletonAssetData Skeleton;
    Skeleton.LogicalPath = "test/walker";
    Skeleton.Joints.resize(7);
    Skeleton.Joints[0].Name = "Root";
    Skeleton.Joints[1].Name = "Hips";
    Skeleton.Joints[1].ParentIndex = 0;
    Skeleton.Joints[1].BindTranslation = core::Vec3{0.0f, 0.9f, 0.0f};
    Skeleton.Joints[4].Name = "Chest";
    Skeleton.Joints[4].ParentIndex = 1;
    Skeleton.Joints[4].BindTranslation = core::Vec3{0.0f, 0.3f, 0.0f};
    Skeleton.Joints[5].Name = "LeftUpperArm";
    Skeleton.Joints[5].ParentIndex = 4;
    Skeleton.Joints[5].BindTranslation = core::Vec3{-0.2f, 0.1f, 0.0f};
    Skeleton.Joints[6].Name = "RightUpperArm";
    Skeleton.Joints[6].ParentIndex = 4;
    Skeleton.Joints[6].BindTranslation = core::Vec3{0.2f, 0.1f, 0.0f};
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
    f32 SwayM = 0.0f;
    bool Hops = false;
    f32 ChestTurnRad = 0.0f;
};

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
    OutPose[4].Rotation = glm::angleAxis(Clip.ChestTurnRad, core::Vec3{0.0f, 1.0f, 0.0f});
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
    const std::vector<anim::MotionPlaybackVariant>& Variants = {},
    const std::vector<u8>& AimClips = {}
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
        anim::MotionFeatureJoints{.Hips = 1, .LeftUpperArm = 5, .RightUpperArm = 6, .LeftFoot = 2, .RightFoot = 3},
        Paths,
        Durations,
        Variants,
        Sampler,
        anim::MotionFeatureWeights{},
        anim::MotionActivityRules{},
        AimClips
    );
}

}  // namespace

namespace {

anim::MotionShownPose ShownWalkerPose(
    const asset::SkeletonAssetData& Skeleton,
    const WalkerClip& Clip,
    f32 TimeSec,
    f32 DeltaSec
) {
    std::vector<anim::JointLocalTransform> Pose;
    std::vector<core::Mat4> Model;
    SampleWalker(Skeleton, Clip, TimeSec - DeltaSec, Pose);
    anim::ComputeModelMatrices(Skeleton, Pose, Model);
    anim::MotionShownPose Shown;
    Shown.PreviousHipsM = core::Vec3{Model[1][3]};
    Shown.PreviousLeftFootM = core::Vec3{Model[2][3]};
    Shown.PreviousRightFootM = core::Vec3{Model[3][3]};
    SampleWalker(Skeleton, Clip, TimeSec, Pose);
    anim::ComputeModelMatrices(Skeleton, Pose, Model);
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
    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 0.0f, 0.3f);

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

    const anim::MotionTrajectoryQuery Start =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 0.0f, 0.3f);
    CHECK(Start.PositionsM[0].y < 0.0f);
    CHECK(Start.PositionsM[2].y > -2.0f);
    CHECK(Start.PositionsM[1].y - Start.PositionsM[2].y > Start.PositionsM[0].y - Start.PositionsM[1].y);

    const anim::MotionTrajectoryQuery Turn =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.0f}, core::Vec2{0.0f, -2.0f}, 0.25f, 2.0f, 0.3f);
    CHECK(Turn.Directions[0].x < 0.0f);
    CHECK(Turn.Directions[2].x < Turn.Directions[0].x);
    const f32 FirstTurn = core::YawRadOfXz(Turn.Directions[0]);
    const f32 LastTurn = core::YawRadOfXz(Turn.Directions[2]);
    CHECK(FirstTurn > 0.0f);
    CHECK(LastTurn - FirstTurn < FirstTurn * 2.0f);
}

TEST_CASE("A steady gait is a path with no start, stop or turn ahead", "[anim][motionmatching]") {
    const f32 MaxTurnRad = glm::radians(20.0f);
    const auto Predict = [](core::Vec2 VelocityMps, core::Vec2 GoalMps, f32 YawRateRadPerSec) {
        return anim::PredictMotionTrajectory(VelocityMps, GoalMps, 0.25f, YawRateRadPerSec, 0.3f);
    };
    CHECK(
        anim::PredictsSteadyGait(Predict({0.0f, -1.6f}, {0.0f, -1.6f}, 0.0f), MaxTurnRad, anim::MotionActivityRules{})
    );
    CHECK(
        anim::PredictsSteadyGait(Predict({-1.0f, 0.0f}, {-1.0f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionActivityRules{})
    );
    CHECK(anim::PredictsSteadyGait(Predict({0.0f, 0.0f}, {0.0f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionActivityRules{}));
    CHECK_FALSE(
        anim::PredictsSteadyGait(Predict({0.0f, 0.0f}, {0.0f, -1.6f}, 0.0f), MaxTurnRad, anim::MotionActivityRules{})
    );
    CHECK_FALSE(
        anim::PredictsSteadyGait(Predict({0.0f, -1.6f}, {0.0f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionActivityRules{})
    );
    CHECK_FALSE(
        anim::PredictsSteadyGait(Predict({0.0f, -1.6f}, {0.0f, -1.6f}, 3.0f), MaxTurnRad, anim::MotionActivityRules{})
    );
    CHECK_FALSE(
        anim::PredictsSteadyGait(Predict({0.0f, -1.6f}, {-1.6f, 0.0f}, 0.0f), MaxTurnRad, anim::MotionActivityRules{})
    );
    CHECK(
        anim::PredictsSteadyGait(Predict({0.0f, -1.6f}, {-0.2f, -1.6f}, 0.0f), MaxTurnRad, anim::MotionActivityRules{})
    );
    CHECK(
        anim::PredictsSteadyGait(
            Predict({0.0f, -1.6f}, {0.0f, -1.6f}, 0.3f),
            glm::radians(60.0f),
            anim::MotionActivityRules{}
        )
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
    REQUIRE(Database.Frames.size() == usize{3} * 91u);
    REQUIRE(Database.Features.size() == Database.Frames.size() * anim::MotionFeatureCount);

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
    const auto MiddleFrame = static_cast<usize>(anim::FindMotionFrame(Database, 2, 1.0f));
    const anim::MotionSearchResult Fast = SearchFor(core::Vec2{0.0f, -3.0f}, 0.0f, MiddleFrame);
    REQUIRE(Fast.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(Fast.FrameIndex)].ClipIndex == 1u);
    const anim::MotionSearchResult Slow = SearchFor(core::Vec2{0.0f, -1.0f}, 0.0f, SlowFrame);
    CHECK(Database.Frames[static_cast<usize>(Slow.FrameIndex)].ClipIndex == 0u);
    const anim::MotionSearchResult Turning = SearchFor(core::Vec2{0.0f, -1.5f}, 1.2f, SlowFrame);
    CHECK(Database.Frames[static_cast<usize>(Turning.FrameIndex)].ClipIndex == 2u);

    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -1.0f}, core::Vec2{0.0f, -1.0f}, 0.25f, 0.0f, 10.0f);
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, SlowFrame, nullptr, Path, Query);
    const anim::MotionSearchResult Excluded = anim::SearchMotionDatabase(Database, Query, 0, 1.0f, 0.2f);
    const anim::MotionDatabaseFrame& Picked = Database.Frames[static_cast<usize>(Excluded.FrameIndex)];
    CHECK((Picked.ClipIndex != 0u || std::abs(Picked.TimeSec - 1.0f) > 0.2f));
    CHECK(Excluded.Cost >= Slow.Cost);

    const anim::MotionDatabase Again = BuildWalkerDatabase(Skeleton, Clips);
    CHECK(Again.Features == Database.Features);
}

TEST_CASE("Motion search prefers a clip that gets to the asked heading and speed", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const WalkerClip Straight{.SpeedMps = 1.0f};
    const WalkerClip Turning{.SpeedMps = 1.0f, .TurnRateRadPerSec = 0.75f};
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, {Straight, Turning});
    const anim::MotionArrivalRules Rules{.MissCost = 1000.0f};
    const anim::MotionGoal TurnLeft{.TurnRad = std::numbers::pi_v<f32> * 0.5f, .SpeedMps = 1.0f};

    CHECK_FALSE(anim::FindMotionArrival(Database, 0, 0.0f, TurnLeft, Rules).has_value());
    const f32 ArriveSec = test::ValueOf(anim::FindMotionArrival(Database, 1, 0.0f, TurnLeft, Rules)).AfterSec;
    CHECK(ArriveSec == Approx(1.2f).margin(0.15f));
    CHECK(
        test::ValueOf(anim::FindMotionArrival(Database, 0, 0.0f, {.SpeedMps = 1.0f}, Rules)).AfterSec == Approx(0.5f)
    );
    CHECK_FALSE(anim::FindMotionArrival(Database, 0, 0.0f, {.SpeedMps = 3.0f}, Rules).has_value());
    CHECK_FALSE(anim::FindMotionArrival(Database, 0, 0.0f, {}, Rules).has_value());

    std::array<f32, anim::MotionFeatureCount> Query{};
    const anim::MotionTrajectoryQuery Ahead =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -1.0f}, core::Vec2{0.0f, -1.0f}, 0.25f, 0.0f, 0.3f);
    anim::BuildMotionQuery(Database, 0, nullptr, Ahead, Query);
    const auto BestClip = [&](const anim::MotionGaitQuery& Gait) {
        const anim::MotionSearchResult Best = anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, Gait);
        const auto Frame = static_cast<usize>(Best.FrameIndex);
        CHECK(anim::MotionFrameCost(Database, Query, Frame, Gait) == Approx(Best.Cost));
        CHECK(anim::MotionFrameCostBreakdown(Database, Query, Frame, Gait).Total() == Approx(Best.Cost));
        return Database.Frames[Frame].ClipIndex;
    };
    CHECK(BestClip({}) == 0u);
    CHECK(BestClip({.Goal = TurnLeft, .Arrival = Rules}) == 1u);
    const std::array<f32, 2> StraightCostsMore{1000.0f, 0.0f};
    CHECK(BestClip({.SourceCosts = StraightCostsMore}) == 1u);
}

TEST_CASE("An aim clip faces where its shoulders do and may go another way", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const f32 SixtyDeg = glm::radians(60.0f);
    const WalkerClip Straight{.SpeedMps = 1.0f};
    const WalkerClip ToTheLeft{.SpeedMps = 1.0f, .ChestTurnRad = -SixtyDeg};
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, {Straight, ToTheLeft}, {}, {0, 1});
    CHECK(anim::SampleMotionRoot(Database, 1, 1.0f).YawRad == Approx(-SixtyDeg).margin(0.01f));

    const anim::MotionArrivalRules Rules{.MissCost = 1000.0f};
    const anim::MotionGoal Ahead{.TravelRad = 0.0f, .SpeedMps = 1.0f};
    const anim::MotionGoal Left{.TravelRad = glm::radians(70.0f), .SpeedMps = 1.0f};
    CHECK(anim::FindMotionArrival(Database, 0, 0.0f, Ahead, Rules).has_value());
    CHECK_FALSE(anim::FindMotionArrival(Database, 0, 0.0f, Left, Rules).has_value());
    CHECK_FALSE(anim::FindMotionArrival(Database, 1, 0.0f, Ahead, Rules).has_value());
    const anim::MotionArrival Arrival = test::ValueOf(anim::FindMotionArrival(Database, 1, 0.0f, Left, Rules));
    CHECK(Arrival.TurnLeftRad == Approx(0.0f).margin(0.01f));
    CHECK(glm::degrees(Arrival.TravelLeftRad) == Approx(10.0f).margin(1.0f));

    const anim::MotionDatabase WithoutAim = BuildWalkerDatabase(Skeleton, {Straight});
    CHECK(WithoutAim.Scale == Database.Scale);
    CHECK(WithoutAim.Offset == Database.Offset);
}

TEST_CASE("A clip that turns too little costs what the capsule must steer", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, {WalkerClip{.SpeedMps = 1.0f}});
    const anim::MotionGoal SlightlyLeft{.TurnRad = glm::radians(20.0f), .SpeedMps = 1.0f};
    const anim::MotionArrivalRules Free{.MissCost = 1000.0f};
    const anim::MotionArrivalRules Costly{.MissCost = 1000.0f, .SteerCostPerDeg = 2.0f};

    const anim::MotionArrival Arrival = test::ValueOf(anim::FindMotionArrival(Database, 0, 0.0f, SlightlyLeft, Costly));
    CHECK(Arrival.TurnLeftRad == Approx(SlightlyLeft.TurnRad).margin(0.01f));
    const std::array<f32, anim::MotionFeatureCount> Query{};
    const f32 FreeCost = anim::MotionFrameCost(Database, Query, 0, {.Goal = SlightlyLeft, .Arrival = Free});
    const f32 SteeredCost = anim::MotionFrameCost(Database, Query, 0, {.Goal = SlightlyLeft, .Arrival = Costly});
    CHECK(SteeredCost - FreeCost == Approx(40.0f).margin(1.0f));
}

TEST_CASE("A clip cut out of a walk keeps its speed at both ends", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, {WalkerClip{.SpeedMps = 1.5f}});
    constexpr f32 StepSec = 0.05f;
    const auto SpeedFrom = [&](f32 TimeSec) {
        const core::Vec3 From = anim::SampleMotionRoot(Database, 0, TimeSec).PositionM;
        const core::Vec3 To = anim::SampleMotionRoot(Database, 0, TimeSec + StepSec).PositionM;
        return glm::distance(From, To) / StepSec;
    };
    CHECK(SpeedFrom(0.0f) == Approx(1.5f).margin(0.02f));
    CHECK(SpeedFrom(4.0f - 2.0f * StepSec) == Approx(1.5f).margin(0.02f));
}

TEST_CASE("Motion matching past trajectory reads where the character came from", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Database =
        BuildWalkerDatabase(Skeleton, std::vector<WalkerClip>{WalkerClip{.SpeedMps = 1.0f}});
    auto Raw = [&](usize Frame, usize Column) {
        return Database.Row(Frame)[Column] * Database.Scale[Column] + Database.Offset[Column];
    };
    const auto Walking = static_cast<usize>(anim::FindMotionFrame(Database, 0, 1.0f));
    const usize FarPastZ = anim::MotionFeaturePastPositionOffset + 5;
    CHECK(Raw(Walking, FarPastZ) == Approx(anim::MotionTrajectoryPastTimesSec.back()).margin(0.02f));
    CHECK(Raw(Walking, anim::MotionFeaturePastDirectionOffset + 5) == Approx(-1.0f).margin(1e-3f));
    CHECK(Raw(0, FarPastZ) == Approx(0.0f).margin(1e-3f));

    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, Walking, nullptr, anim::MotionTrajectoryQuery{}, Query);
    for (usize Column = anim::MotionFeaturePastPositionOffset; Column < anim::MotionFeatureCount; ++Column) {
        CHECK(Query[Column] == Database.Row(Walking)[Column]);
    }

    for (const f32 RateHz : {60.0f, 144.0f}) {
        anim::MotionRootHistory History;
        const f32 YawRad = std::numbers::pi_v<f32> * 0.5f;
        const auto Ticks = static_cast<i32>(RateHz * 1.5f);
        for (i32 Tick = 0; Tick <= Ticks; ++Tick) {
            const f32 TimeSec = static_cast<f32>(Tick) / RateHz;
            anim::RecordMotionRootHistory(
                History,
                core::DVec2{-static_cast<f64>(TimeSec), 0.0},
                YawRad,
                Tick == 0 ? 0.0f : 1.0f / RateHz
            );
        }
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

    anim::MotionRootHistory Turning;
    for (i32 Tick = 0; Tick <= 90; ++Tick) {
        const f32 TimeSec = static_cast<f32>(Tick) / 60.0f;
        const f64 TimeSecD = static_cast<f64>(TimeSec);
        const core::DVec2 Position{std::cos(TimeSecD) - 1.0, -std::sin(TimeSecD)};
        anim::RecordMotionRootHistory(Turning, Position, TimeSec, Tick == 0 ? 0.0f : 1.0f / 60.0f);
    }
    anim::MotionTrajectoryQuery Curve;
    anim::ReadMotionRootHistory(Turning, Curve);
    const f32 BackSec = anim::MotionTrajectoryPastTimesSec.back();
    CHECK(core::YawRadOfXz(Curve.PastDirections.back()) == Approx(-BackSec).margin(0.01f));
    CHECK(Curve.PastPositionsM.back().x < -0.1f);
    CHECK(glm::length(Curve.PastPositionsM.back()) == Approx(2.0f * std::sin(BackSec * 0.5f)).margin(0.01f));

    anim::MotionRootHistory Fresh;
    anim::RecordMotionRootHistory(Fresh, core::DVec2{3.0, 4.0}, 1.0f, 0.0f);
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
        anim::MotionPlaybackVariant{.PlaybackScale = 1.5f, .TravelSpeedScale = 2.25f},
    };
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, Clips, Variants);
    REQUIRE(Database.Clips.size() == 4u);
    CHECK(Database.Clips[1].SourceIndex == 0u);
    CHECK(Database.Clips[1].Variant == Variants[1]);
    CHECK(Database.Clips[2].SourceIndex == 1u);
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
    CHECK(Raw(Plain, HipsZ) == Approx(-1.0f).margin(1e-3f));
    CHECK(Raw(Fast, HipsZ) == Approx(-2.25f).margin(1e-2f));
    CHECK(Raw(Fast, FarZ) == Approx(-2.25f).margin(1e-2f));
    const usize FarDirectionX = anim::MotionFeatureTrajectoryDirectionOffset + 4;
    const i64 FastTurn = anim::FindMotionFrame(Database, 3, 1.0f);
    CHECK(Raw(FastTurn, FarDirectionX) == Approx(-std::sin(0.75f)).margin(1e-3f));

    const anim::MotionTrajectoryQuery Path =
        anim::PredictMotionTrajectory(core::Vec2{0.0f, -2.25f}, core::Vec2{0.0f, -2.25f}, 0.25f, 0.0f, 10.0f);
    std::array<f32, anim::MotionFeatureCount> Query{};
    anim::BuildMotionQuery(Database, static_cast<usize>(Fast), nullptr, Path, Query);
    const anim::MotionSearchResult Best = anim::SearchMotionDatabase(Database, Query);
    REQUIRE(Best.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(Best.FrameIndex)].ClipIndex == 1u);

    CHECK(BuildWalkerDatabase(Skeleton, Clips).Clips.size() == 2u);
}

TEST_CASE("Motion database frames know which foot stands", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Marching = BuildWalkerDatabase(Skeleton, {WalkerClip{.SpeedMps = 0.0f}});
    const anim::MotionDatabase Hopping = BuildWalkerDatabase(Skeleton, {WalkerClip{.SpeedMps = 0.0f, .Hops = true}});
    const auto StandsAt = [](const anim::MotionDatabase& Database, f32 TimeSec) {
        const auto Frame = static_cast<usize>(std::lround(TimeSec * Database.SampleRateHz));
        return Database.Frames[Frame].FootStands;
    };
    constexpr f32 FeetFarthestApartSec = 0.3125f;
    constexpr f32 FeetPassingSec = 0.625f;
    constexpr f32 HighestInHopSec = 0.9f;
    CHECK(StandsAt(Marching, FeetFarthestApartSec) == std::array{true, true});
    CHECK(StandsAt(Marching, FeetPassingSec) == std::array{false, false});
    CHECK(StandsAt(Marching, HighestInHopSec) == std::array{true, true});
    CHECK(StandsAt(Hopping, HighestInHopSec) == std::array{false, false});
}

TEST_CASE("Motion search keeps the first of frames that cost the same", "[anim][motionmatching]") {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const std::vector<WalkerClip> Clips{WalkerClip{.SpeedMps = 1.0f}, WalkerClip{.SpeedMps = 1.0f}};
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, Clips);
    const auto First = static_cast<usize>(anim::FindMotionFrame(Database, 0, 1.0f));
    const auto Second = static_cast<usize>(anim::FindMotionFrame(Database, 1, 1.0f));
    REQUIRE(First < Second);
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
    CHECK(SearchWithSecondMoved(1.0e-6f) == static_cast<i64>(First));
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

    const std::vector<anim::MotionRoot>& Roots = Database.SourceRoots[0];
    REQUIRE(Roots.size() > 60u);
    f32 WidestSwayM = 0.0f;
    for (usize Sample = 15; Sample + 15 < Roots.size(); ++Sample) {
        WidestSwayM = std::max(WidestSwayM, std::abs(Roots[Sample].PositionM.x));
    }
    CHECK(WidestSwayM < 0.02f);
    const anim::MotionRoot Between = anim::SampleMotionRoot(Database, 0, 1.01f);
    CHECK(Between.PositionM.z == Approx(-1.01f).margin(0.02f));

    bool AnyWalkRunning = false;
    bool AnyHopRunning = false;
    for (const auto& Frame : Database.Frames) {
        if (Frame.ClipIndex == 0) {
            AnyWalkRunning = AnyWalkRunning || Frame.Running;
        } else {
            AnyHopRunning = AnyHopRunning || Frame.Running;
        }
    }
    CHECK_FALSE(AnyWalkRunning);
    CHECK(AnyHopRunning);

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
        anim::MotionGaitQuery{.Running = false, .MismatchCost = 100.0f}
    );
    const anim::MotionSearchResult Run = anim::SearchMotionDatabase(
        Database,
        Query,
        -1,
        0.0f,
        0.0f,
        anim::MotionGaitQuery{.Running = true, .MismatchCost = 100.0f}
    );
    REQUIRE(Walk.FrameIndex >= 0);
    REQUIRE(Run.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(Walk.FrameIndex)].ClipIndex == 0u);
    CHECK(Database.Frames[static_cast<usize>(Run.FrameIndex)].Running);
    CHECK(
        Run.Cost ==
        Approx(
            anim::MotionFrameCost(
                Database,
                Query,
                static_cast<usize>(Run.FrameIndex),
                anim::MotionGaitQuery{.Running = true, .MismatchCost = 100.0f}
            )
        )
    );

    const anim::MotionGaitQuery WantRun{.Running = true, .MismatchCost = 100.0f};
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
    const anim::MotionDatabase Database = BuildWalkerDatabase(
        Skeleton,
        {WalkerClip{.SpeedMps = 1.0f}, WalkerClip{.SpeedMps = 3.0f}, WalkerClip{.SpeedMps = 1.0f, .Hops = true}}
    );

    usize SlowHopRunningFrame = Database.Frames.size();
    for (usize Frame = 0; Frame < Database.Frames.size(); ++Frame) {
        const u32 Clip = Database.Frames[Frame].ClipIndex;
        if (Database.Frames[Frame].RemainingSec > 0.5f) {
            CHECK(Database.Frames[Frame].EndSpeedMps == Approx(Clip == 1u ? 3.0f : 1.0f).margin(0.05f));
        }
        const bool LastOfClip = Frame + 1 == Database.Frames.size() || Database.Frames[Frame + 1].ClipIndex != Clip;
        if (LastOfClip) {
            CHECK(Database.Frames[Frame].RemainingSec == 0.0f);
        } else {
            CHECK(
                Database.Frames[Frame].RemainingSec ==
                Approx(
                    Database.Frames[Frame + 1].RemainingSec +
                    (Database.Frames[Frame + 1].TimeSec - Database.Frames[Frame].TimeSec)
                )
            );
        }
        if (Clip == 2u && Database.Frames[Frame].Running && SlowHopRunningFrame == Database.Frames.size()) {
            SlowHopRunningFrame = Frame;
        }
    }
    CHECK(Database.Frames[0].RemainingSec > 1.0f);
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

    const anim::MotionGaitQuery ByFeet{.Running = true, .MismatchCost = 100.0f};
    const anim::MotionGaitQuery BySpeed{.Running = true, .MismatchCost = 100.0f, .RunSpeedMps = 2.0f};
    const anim::MotionGaitQuery BySpeedOrFlight{
        .Running = true,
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

    anim::MotionGaitQuery Late = BySpeed;
    Late.MinRemainingSec = 1.5f;
    const anim::MotionSearchResult Kept = anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, Late);
    REQUIRE(Kept.FrameIndex >= 0);
    CHECK(Database.Frames[static_cast<usize>(Kept.FrameIndex)].RemainingSec >= 1.5f);
    Late.MinRemainingSec = 100.0f;
    CHECK(anim::SearchMotionDatabase(Database, Query, -1, 0.0f, 0.0f, Late).FrameIndex == -1);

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

TEST_CASE(
    "Removing the motion root puts the hips at the origin facing forward (-Z), applying it puts them back",
    "[anim][motionmatching]"
) {
    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    std::vector<anim::JointLocalTransform> Pose;
    SampleWalker(Skeleton, WalkerClip{.SpeedMps = 1.5f, .TurnRateRadPerSec = 1.2f}, 2.0f, Pose);
    std::vector<core::Mat4> Model;
    anim::ComputeModelMatrices(Skeleton, Pose, Model);
    const anim::MotionRoot Root = anim::ComputeMotionRoot(Model[1], core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(Root.YawRad == Approx(2.4f).margin(1e-4f));
    anim::RemoveMotionRoot(Skeleton, 1, Root, Model, Pose);
    anim::ComputeModelMatrices(Skeleton, Pose, Model);
    CHECK(Model[1][3].x == Approx(0.0f).margin(1e-4f));
    CHECK(Model[1][3].y == Approx(0.9f).margin(1e-4f));
    CHECK(Model[1][3].z == Approx(0.0f).margin(1e-4f));
    const anim::MotionRoot After = anim::ComputeMotionRoot(Model[1], core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(After.YawRad == Approx(0.0f).margin(1e-4f));

    anim::ApplyMotionRoot(Skeleton, 1, Root, Model, Pose);
    anim::ComputeModelMatrices(Skeleton, Pose, Model);
    const anim::MotionRoot Applied = anim::ComputeMotionRoot(Model[1], core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(glm::distance(Applied.PositionM, Root.PositionM) < 1e-4f);
    CHECK(Applied.YawRad == Approx(Root.YawRad).margin(1e-4f));
    CHECK(glm::length(Root.PositionM) > 0.1f);
}

TEST_CASE("Animation graphs read motion_matching", "[anim][motionmatching]") {
    const core::Json Root = plana::test::ParseJsonText(
        R"({"motion_matching": {"clips": ["a/anim_X", "a/anim_Y"], "search_interval_sec": 0.2,
                                "trajectory_direction_weight": 2.0,
                                "root_follow_half_life_sec": 0.3, "root_pull_ratio": 0.25,
                                "max_root_yaw_offset_deg": 150, "gait_mismatch_cost": 5,
                                "run_speed_mps": 2.0, "predict_from_intent": true,
                                "activity_mismatch_cost": 3.0, "torso_lead_ratio": 0.4,
                                "gait_from_speed": true, "gait_flight_also_runs": true,
                                "min_remaining_sec": 0.3,
                                "turn_clips": ["a/anim_Y"], "turn_clip_min_deg": 120,
                                "max_torso_lead_deg": 30,
                                "variants": [{"playback_scale": 1.3, "travel_speed_scale": 1.8}]}})"
    );
    const core::Result<anim::AnimationGraph> Matched = anim::ParseAnimationGraph(Root);
    REQUIRE(Matched);
    const core::Result<anim::AnimationGraph> Empty = anim::ParseAnimationGraph(core::Json::MakeObject());
    REQUIRE(Empty);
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
    CHECK(Matched->MotionMatching.ActivityMismatchCost == Approx(3.0f));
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
    CHECK(Matched->MotionMatching.Variants[0].PlaybackScale == Approx(1.3f));
    CHECK(Matched->MotionMatching.Variants[0].TravelSpeedScale == Approx(1.8f));
    CHECK_FALSE(Empty->MotionMatching.IsEnabled());

    CHECK_FALSE(Patched(R"({"search_interval_sec": -1})"));
    CHECK(Empty->MotionMatching.ClipCosts.empty());
    const core::Result<anim::AnimationGraph> Arriving = Patched(
        R"({"clip_costs": {"a/anim_Y": 12}, "clip_moves_capsule": true, "miss_goal_cost": 60, "steer_deg_per_sec": 45})"
    );
    REQUIRE(Arriving);
    CHECK(Arriving->MotionMatching.ClipCosts == std::vector<f32>{0.0f, 12.0f});
    CHECK(Arriving->MotionMatching.ClipMovesCapsule);
    CHECK(Arriving->MotionMatching.Arrival.MissCost == Approx(60.0f));
    CHECK(Arriving->MotionMatching.SteerDegPerSec == Approx(45.0f));
    CHECK_FALSE(Patched(R"({"clip_costs": {"a/anim_Z": 1}})"));
    const core::Result<anim::AnimationGraph> Costly = Patched(R"({"min_cost_improvement": 0.5})");
    REQUIRE(Costly);
    CHECK(Costly->MotionMatching.MinCostImprovement == Approx(0.5f));
    const core::Result<anim::AnimationGraph> SlowArms = Patched(R"({"upper_body_pose_jump_half_life_sec": 0.2})");
    REQUIRE(SlowArms);
    CHECK(SlowArms->MotionMatching.UpperBodyPoseJumpHalfLifeSec == Approx(0.2f));
    const core::Result<anim::AnimationGraph> HybridGraph = Patched(
        R"({"steady_gait_blend": true, "steady_gait_hold_sec": 0.5, "steady_gait_max_turn_deg": 15,
            "steady_gait_max_root_offset_m": 0.08})"
    );
    REQUIRE(HybridGraph);
    const anim::MotionMatchingDescription& Hybrid = HybridGraph->MotionMatching;
    CHECK(Hybrid.SteadyGaitBlend);
    CHECK(Hybrid.SteadyGaitHoldSec == Approx(0.5f));
    CHECK(Hybrid.SteadyGaitMaxTurnDeg == Approx(15.0f));
    CHECK(Hybrid.SteadyGaitMaxRootOffsetM == Approx(0.08f));
    CHECK_FALSE(Empty->MotionMatching.SteadyGaitBlend);
    CHECK(Hybrid.Clips.size() == 2u);
    CHECK(Hybrid.Variants.size() == 1u);
    CHECK_FALSE(Patched(R"({"variants": [{"playback_scale": 0}]})"));
    CHECK_FALSE(Patched(R"({"root_pull_ratio": -0.5})"));
    CHECK_FALSE(Patched(R"({"min_remaining_sec": -0.1})"));
    CHECK_FALSE(Patched(R"({"turn_clips": ["a/anim_Z"]})"));
    CHECK_FALSE(Patched(R"({"turn_clip_min_deg": -10})"));
    const core::Result<anim::AnimationGraph> Aiming = Patched(R"({"aim_clips": ["a/anim_Y"]})");
    REQUIRE(Aiming);
    CHECK(Aiming->MotionMatching.AimClips == std::vector<u8>{0, 1});
    CHECK_FALSE(Patched(R"({"aim_clips": ["a/anim_Z"]})"));
    CHECK_FALSE(Patched(R"({"aim_clips": ["a/anim_X", "a/anim_Y"]})"));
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

    Error = RejectMessage(
        R"({"states": {"Jumping": {
        "clip": "engine://a/jump", "loopping": true
    }}})"
    );
    CHECK(Error.find("states.Jumping") != std::string::npos);
    CHECK(Error.find("'loopping'") != std::string::npos);

    Error = RejectMessage(
        R"({"states": {"Jumping": {
        "clip": "engine://a/jump", "moving_clips": ["engine://a/jump_run", "a/jump_run_mirror"]
    }}})"
    );
    CHECK(Error.find("moving_clips") != std::string::npos);
    Error = RejectMessage(R"({"states": {"Jumping": {"clip": "a/jump"}}})");
    CHECK(Error.find("engine://") != std::string::npos);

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
    CHECK(Chained->StateClips.at("Roll"_id).OnFinishState == "Sit"_id);
    CHECK(Chained->StateClips.at("Roll"_id).EnterHalfLifeSec == Approx(0.03f));
    CHECK(Chained->StateClips.at("Sit"_id).EnterHalfLifeSec == 0.0f);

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
    const anim::AnimationStateClipDescription& Jumping = Jumps->StateClips.at("Jumping"_id);
    CHECK(Jumping.AirClipPath == core::AnimationClipPath("engine://a/air"));
    CHECK(Jumping.MovingAirClips == std::vector{core::AnimationClipPath("engine://a/run_air")});
    CHECK(Jumping.AirStartSec == Approx(0.1f));
    CHECK(Jumping.AirBlendSec == Approx(0.2f));
    CHECK(Jumping.AirRiseSpeedMps == Approx(4.0f));
    CHECK(Jumping.AirFallSpeedMps == Approx(7.0f));
    CHECK(Jumping.LandClipPath == core::AnimationClipPath("engine://a/land"));
    CHECK(Jumping.MovingLandClips == std::vector{core::AnimationClipPath("engine://a/run_land")});
    CHECK(Jumping.LandContactSec == Approx(0.05f));
    CHECK(Jumping.LandBlendOutSec == Approx(0.3f));
}

#if defined(PLANA_TEST_CONTENT_DIR)

namespace {

struct MatchedWalk {
    bool Active = false;
    u32 JumpCount = 0;
    u32 DatabaseFrames = 0;
    f32 SteadyFootSkateMps = 0.0f;
    u32 LeftFootsteps = 0;
    u32 RightFootsteps = 0;
    f32 MaxTorsoTwistRad = 0.0f;
    f32 MaxClipSpeedChangeMps = 0.0f;
    f32 MinWalkingClipMps = 1e6f;
    std::optional<f32> SetOffAfterSec;
    std::optional<f32> StopsAfterSec;
    i32 StartBlendTicks = 0;
    i32 StraightBlendTicks = 0;
    i32 StopBlendTicks = 0;
    u32 SourceSwitchCount = 0;
    std::vector<core::Mat4> FinalModel;
};

MatchedWalk RunMatchedWalk(
    const char* GraphPatch = nullptr,
    std::string_view Graph = test::BasicMotionMatchingGraph,
    f32 StandFirstSec = 0.0f
) {
    core::JobPool Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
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
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/mpfb2_human.glb/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
        core::AnimationGraphPath(core::PathText{Graph});

    const f32 DeltaSec = 1.0f / 60.0f;
    const i32 Ticks = 480 + static_cast<i32>(std::lround(StandFirstSec / DeltaSec));
    const f32 WalkMps = 1.0f;
    core::Vec3 Position{0.0f, 0.0f, 0.0f};
    f32 YawRad = 0.0f;
    MatchedWalk Result;
    f32 SkateSum = 0.0f;
    i32 SkateSamples = 0;
    core::Vec3 PreviousClipMps{0.0f};
    core::Vec3 PreviousLeft{0.0f};
    core::Vec3 PreviousRight{0.0f};
    bool PreviousLeftLower = false;
    bool HasPreviousFoot = false;
    constexpr f32 StopSec = 6.5f;
    u32 JumpsWhileStanding = 0;
    u32 JumpsBeforeStop = 0;
    for (i32 Tick = 0; Tick < Ticks; ++Tick) {
        const f32 TimeSec = static_cast<f32>(Tick) * DeltaSec - StandFirstSec;
        const bool AsksToWalk = TimeSec >= 0.0f && TimeSec < StopSec;
        f32 Speed = WalkMps;
        if (TimeSec < 1.0f) {
            Speed = WalkMps * std::max(0.0f, TimeSec);
        } else if (TimeSec > StopSec) {
            Speed = std::max(0.0f, WalkMps * (7.3f - TimeSec) / 0.8f);
        }
        const f32 TurnRate = (TimeSec > 3.0f && TimeSec < 4.0f) ? std::numbers::pi_v<f32> * 0.5f : 0.0f;
        YawRad += TurnRate * DeltaSec;
        const core::Quat Rotation = glm::angleAxis(YawRad, core::Axis::Up);
        Position += Rotation * (core::Axis::Forward * (Speed * DeltaSec));
        auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        auto EditedTransform = *Transform;
        EditedTransform.Position = core::WorldPosition64{Position.x, Position.y, Position.z};
        EditedTransform.Rotation = Rotation;
        World.Set(Entity, EditedTransform);
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Entity);
        Motion.LocalMoveVelocityXzMps = core::Vec2{0.0f, -Speed};
        Motion.LocalMoveInput = core::Vec2{0.0f, AsksToWalk ? -1.0f : 0.0f};
        Motion.AskedSpeedMps = AsksToWalk ? WalkMps : 0.0f;
        Motion.LocomotionSpeedMps = Speed;
        World.ClearMessages();
        test::RunAnimationTick(Animation, World, Assets, Jobs, DeltaSec);
        for (const anim::AnimationNotifyMessage& Event : World.ReadMessages<anim::AnimationNotifyMessage>()) {
            Result.LeftFootsteps += Event.EventName == "FootstepLeft"_id ? 1u : 0u;
            Result.RightFootsteps += Event.EventName == "FootstepRight"_id ? 1u : 0u;
        }
        if (World.Get<anim::AnimatorRuntimeComponent>(Entity).MotionMatching.PlaysBlendSpace) {
            Result.StartBlendTicks += TimeSec < 0.25f ? 1 : 0;
            Result.StraightBlendTicks += (TimeSec > 2.0f && TimeSec < 3.0f) ? 1 : 0;
            Result.StopBlendTicks += (TimeSec > 6.6f && TimeSec < 7.3f) ? 1 : 0;
        }

        const u32 Jumps = World.Get<anim::AnimatorRuntimeComponent>(Entity).MotionMatching.JumpCount;
        if (TimeSec < 0.0f) {
            JumpsWhileStanding = Jumps;
        } else if (Jumps > JumpsWhileStanding && !Result.SetOffAfterSec.has_value()) {
            Result.SetOffAfterSec = TimeSec;
        }
        if (TimeSec < StopSec) {
            JumpsBeforeStop = Jumps;
        } else if (Jumps > JumpsBeforeStop && !Result.StopsAfterSec.has_value()) {
            Result.StopsAfterSec = TimeSec - StopSec;
        }
        const core::Vec3 ClipMps =
            World.Get<anim::AnimatorRuntimeComponent>(Entity).PendingRootMotion.LocalTranslationDelta / DeltaSec;
        if (TimeSec > 0.1f) {
            Result.MaxClipSpeedChangeMps =
                std::max(Result.MaxClipSpeedChangeMps, glm::distance(ClipMps, PreviousClipMps));
        }
        if (TimeSec > 1.8f && TimeSec < 6.4f) {
            Result.MinWalkingClipMps = std::min(Result.MinWalkingClipMps, glm::length(ClipMps));
        }
        PreviousClipMps = ClipMps;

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
            std::abs(core::WrapSignedRad(core::YawRadOf(ChestForward) - core::YawRadOf(HipsForward)))
        );
        const i32 LeftFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftFoot);
        const i32 RightFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
        REQUIRE(LeftFoot >= 0);
        REQUIRE(RightFoot >= 0);
        const core::Vec3 Left = Position + Rotation * core::Vec3{Model[static_cast<usize>(LeftFoot)][3]};
        const core::Vec3 Right = Position + Rotation * core::Vec3{Model[static_cast<usize>(RightFoot)][3]};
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
    const core::Json& BestCosts = Inspect["motion_matching"]["last_search"]["best"];
    REQUIRE(BestCosts.IsObject());
    CHECK(test::ValueOf(BestCosts["total"].AsF32()) >= 0.0f);
    CHECK(Run->Trajectory.Predicted);
    CHECK(Run->MotionMatching.CurrentFrame >= 0);
    CHECK_FALSE(Run->MotionMatching.JumpPending);
    const core::Json& Matching = Inspect["motion_matching"];
    CHECK(Matching["trajectory"]["positions_m"].Size() == 3u);
    CHECK(Matching["last_query"]["directions"].Size() == 3u);
    CHECK(Run->PoseOutput.PlaysRecordedGait == Run->MotionMatching.Active);
    CHECK(Run->PoseOutput.PoseJumpCount == Run->MotionMatching.JumpCount + Run->MotionMatching.SourceSwitchCount);
    CHECK(Inspect["pose_output"].Contains("plays_recorded_gait"));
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
    CHECK(First.JumpCount >= 2u);
    CHECK(First.JumpCount <= 50u);
    CHECK(First.SteadyFootSkateMps < 0.5f);
    INFO("footsteps left " << First.LeftFootsteps << ", right " << First.RightFootsteps);
    CHECK(First.LeftFootsteps >= 3u);
    CHECK(First.RightFootsteps >= 3u);
    CHECK(First.LeftFootsteps <= First.RightFootsteps + 1u);
    CHECK(First.RightFootsteps <= First.LeftFootsteps + 1u);

    REQUIRE(First.FinalModel.size() == Second.FinalModel.size());
    for (usize Joint = 0; Joint < First.FinalModel.size(); ++Joint) {
        CHECK(First.FinalModel[Joint] == Second.FinalModel[Joint]);
    }
}

TEST_CASE(
    "Standard animation skeleton: a capsule moved by its clip keeps its speed when the clip changes",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const MatchedWalk Walk = RunMatchedWalk(R"({"motion_matching": {"clip_moves_capsule": true}})");
    INFO(
        "jumps " << Walk.JumpCount << ", largest speed change in a tick " << Walk.MaxClipSpeedChangeMps
                 << " m/s, slowest while walking " << Walk.MinWalkingClipMps << " m/s"
    );
    CHECK(Walk.JumpCount >= 2u);
    CHECK(Walk.MaxClipSpeedChangeMps < 0.2f);
    CHECK(Walk.MinWalkingClipMps > 0.4f);
}

TEST_CASE(
    "Standard animation skeleton: a start or a stop does not wait for the next search",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr const char* RarelySearches =
        R"({"motion_matching": {"clip_moves_capsule": true, "miss_goal_cost": 100, "search_interval_sec": 1.0}})";
    const MatchedWalk Walk = RunMatchedWalk(RarelySearches, test::BasicMotionMatchingGraph, 1.5f);
    CHECK(test::ValueOf(Walk.SetOffAfterSec) < 0.1f);
    CHECK(test::ValueOf(Walk.StopsAfterSec) < 0.1f);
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
    CHECK(Lead.MaxTorsoTwistRad > Plain.MaxTorsoTwistRad + glm::radians(2.0f));
    CHECK(Lead.MaxTorsoTwistRad < Plain.MaxTorsoTwistRad + glm::radians(30.0f) + 1e-3f);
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
    CHECK(First.SteadyFootSkateMps < 0.65f);
    REQUIRE(First.FinalModel.size() == Second.FinalModel.size());
    for (usize Joint = 0; Joint < First.FinalModel.size(); ++Joint) {
        CHECK(First.FinalModel[Joint] == Second.FinalModel[Joint]);
    }
}

namespace {

struct JumpLanding {
    bool Played = false;
    bool Ended = false;
    f32 MaxHipsStepChangeM = 0.0f;
    f32 MaxTimelessMoveM = 0.0f;
    f32 HipsSinkAgainM = 0.0f;
};

JumpLanding LandFromJump(f32 SpeedMps) {
    core::JobPool Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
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
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/mpfb2_human.glb/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
        core::AnimationGraphPath(test::MotionMatchingGraph);

    const f32 DeltaSec = 1.0f / 60.0f;
    const f32 JumpSec = 1.5f;
    const f32 JumpUpMps = 4.0f;
    const f32 GravityMps2 = 9.81f;
    const f32 AirSec = 2.0f * JumpUpMps / GravityMps2;
    f32 Distance = 0.0f;
    JumpLanding Result{};
    f32 LowestM = std::numeric_limits<f32>::infinity();
    f32 HighestSinceM = 0.0f;
    core::Vec3 PreviousHips{0.0f};
    core::Vec3 PreviousHipsStep{0.0f};
    for (i32 Tick = 0; Tick < 240; ++Tick) {
        const f32 TimeSec = static_cast<f32>(Tick) * DeltaSec;
        const f32 Speed = std::min(TimeSec, 1.0f) * SpeedMps;
        Distance += Speed * DeltaSec;
        const f32 AirTimeSec = TimeSec - JumpSec;
        const bool InAir = AirTimeSec >= 0.0f && AirTimeSec < AirSec;
        const f32 HeightM = InAir ? AirTimeSec * (JumpUpMps - 0.5f * GravityMps2 * AirTimeSec) : 0.0f;
        auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        auto EditedTransform = *Transform;
        EditedTransform.Position = core::WorldPosition64{0.0, HeightM, -Distance};
        World.Set(Entity, EditedTransform);
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Entity);
        Motion.LocalMoveVelocityXzMps = core::Vec2{0.0f, -Speed};
        Motion.LocalMoveInput = core::Vec2{0.0f, SpeedMps > 0.0f ? -1.0f : 0.0f};
        Motion.AskedSpeedMps = Speed;
        Motion.LocomotionSpeedMps = Speed;
        Motion.OnGround = !InAir;
        Motion.Posture = InAir ? anim::LocomotionAnimationState::Jumping : anim::LocomotionAnimationState::Grounded;
        World.ClearMessages();
        test::RunAnimationTick(Animation, World, Assets, Jobs, DeltaSec);

        const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Entity);
        Result.Played = Result.Played || Run->LandingTimeSec >= 0.0f;
        Result.Ended = Result.Ended || (Result.Played && Run->LandingTimeSec < 0.0f);
        const auto Shown = plana::anim::FindModelSpaceMatrices(World, Entity);
        const std::vector<core::Mat4> ShownByTick(Shown.begin(), Shown.end());
        test::RunAnimationTick(Animation, World, Assets, Jobs, 0.0f);
        const auto ShownAgain = plana::anim::FindModelSpaceMatrices(World, Entity);
        REQUIRE(ShownAgain.size() == ShownByTick.size());
        for (usize Joint = 0; Joint < ShownByTick.size(); ++Joint) {
            Result.MaxTimelessMoveM = std::max(
                Result.MaxTimelessMoveM,
                glm::distance(core::Vec3{ShownAgain[Joint][3]}, core::Vec3{ShownByTick[Joint][3]})
            );
        }
        const std::string LandingClip = Animation.InspectEntity(World, Entity).StringOr("landing_clip");
        CHECK(LandingClip.empty() == (Run->LandingTimeSec < 0.0f));
        const auto Model = plana::anim::FindModelSpaceMatrices(World, Entity);
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(World, Entity);
        REQUIRE(Avatar != nullptr);
        REQUIRE_FALSE(Model.empty());
        const i32 Hips = Avatar->FindJointIndex(asset::HumanoidBoneId::Hips);
        REQUIRE(Hips >= 0);
        const core::Vec3 HipsPosition =
            core::Vec3{Model[static_cast<usize>(Hips)][3]} + core::Vec3{0.0f, HeightM, -Distance};
        const core::Vec3 HipsStep = HipsPosition - PreviousHips;
        if (TimeSec > JumpSec + AirSec && Tick > 1) {
            Result.MaxHipsStepChangeM = std::max(Result.MaxHipsStepChangeM, glm::length(HipsStep - PreviousHipsStep));
        }
        if (TimeSec > JumpSec + AirSec) {
            HighestSinceM = HipsPosition.y < LowestM ? HipsPosition.y : std::max(HighestSinceM, HipsPosition.y);
            Result.HipsSinkAgainM =
                HipsPosition.y < LowestM ? 0.0f : std::max(Result.HipsSinkAgainM, HighestSinceM - HipsPosition.y);
            LowestM = std::min(LowestM, HipsPosition.y);
        }
        PreviousHips = HipsPosition;
        PreviousHipsStep = HipsStep;
    }
    return Result;
}

}  // namespace

TEST_CASE(
    "Standard animation skeleton: a motion matching run lands from a jump through the landing clip without a pop",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const JumpLanding Run = LandFromJump(4.0f);
    INFO("largest change of the hips' step after touchdown " << Run.MaxHipsStepChangeM * 100.0f << " cm");
    CHECK(Run.Played);
    CHECK(Run.Ended);
    INFO("farthest a joint moved in an evaluation without time: " << Run.MaxTimelessMoveM * 100.0f << " cm");
    CHECK(Run.MaxTimelessMoveM < 1e-4f);
    CHECK(Run.MaxHipsStepChangeM < 0.05f);
}

TEST_CASE(
    "Standard animation skeleton: the knees bend only once after a jump on the spot",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const JumpLanding Stand = LandFromJump(0.0f);
    CHECK(Stand.Ended);
    INFO("the hips sank again by " << Stand.HipsSinkAgainM * 100.0f << " cm after the lowest point of the landing");
    CHECK(Stand.HipsSinkAgainM < 0.02f);
}

namespace {

anim::MotionMatchingState TurnBackWhileWalking(f32 SideInput) {
    core::JobPool Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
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
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/mpfb2_human.glb/avatar");
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
        core::AnimationGraphPath(test::MotionMatchingGraph);

    const f32 DeltaSec = 1.0f / 60.0f;
    const f32 WalkMps = 1.25f;
    const core::GroundMoveLimits Limits{
        .AccelerationMps2 = 3.5f,
        .DecelerationMps2 = 2.0f,
        .TurnRateRadPerSec = std::numbers::pi_v<f32>,
        .TurnFrictionPerSec = 3.0f,
        .FaceBeforeAccelerating = true,
    };
    const i32 TurnTick = 150;
    f32 DistanceM = 0.0f;
    for (i32 Tick = 0; Tick <= TurnTick + 8; ++Tick) {
        const f32 Speed = WalkMps * std::min(1.0f, static_cast<f32>(Tick) * DeltaSec);
        DistanceM += Speed * DeltaSec;
        auto Transform = World.Get<world::TransformComponent>(Entity);
        Transform.Position = core::WorldPosition64{0.0, 0.0, -DistanceM};
        World.Set(Entity, Transform);
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Entity);
        Motion.LocalMoveVelocityXzMps = core::Vec2{0.0f, -Speed};
        Motion.LocalMoveInput = Tick < TurnTick ? core::Vec2{0.0f, -1.0f} : core::Vec2{SideInput, 1.0f};
        Motion.AskedSpeedMps = WalkMps;
        Motion.LocomotionSpeedMps = Speed;
        Motion.LocalMoveLimits = Limits;
        World.ClearMessages();
        test::RunAnimationTick(Animation, World, Assets, Jobs, DeltaSec);
    }
    return World.Get<anim::AnimatorRuntimeComponent>(Entity).MotionMatching;
}

}  // namespace

TEST_CASE(
    "Standard animation skeleton: turning right round takes the clip that fits, whichever side the stick leans to",
    "[anim][motionmatching][mannequin]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const anim::MotionMatchingState Left = TurnBackWhileWalking(-0.01f);
    const anim::MotionMatchingState Right = TurnBackWhileWalking(0.01f);
    CHECK(Left.JumpCount == Right.JumpCount);
    CHECK(Left.CurrentFrame == Right.CurrentFrame);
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
    const anim::MotionTrajectoryQuery Turn =
        anim::PredictGroundTrajectory(core::Vec2{0.0f, -1.25f}, core::Vec2{-1.0f, 0.0f}, std::nullopt, 1.25f, Limits);
    CHECK(Turn.PositionsM[0].y < -0.25f);
    CHECK(Turn.PositionsM[2].x < -0.6f);
    CHECK(Turn.Directions[2].x < -0.95f);
    const anim::MotionTrajectoryQuery Pivot =
        anim::PredictGroundTrajectory(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, 1.0f}, std::nullopt, 1.25f, Limits);
    CHECK(glm::length(Pivot.PositionsM[0]) < 0.05f);
    CHECK(Pivot.Directions[0].y > -0.6f);
    CHECK(Pivot.PositionsM[2].y > 0.05f);
}

TEST_CASE("Motion database labels standing, setting off and stopping from the root path", "[anim][motionmatching]") {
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
    const std::vector<anim::MotionActivity> Phases =
        anim::LabelMotionActivities(Roots, RateHz, anim::MotionActivityRules{});
    REQUIRE(Phases.size() == Roots.size());
    const auto At = [&](f32 TimeSec) {
        return Phases[static_cast<usize>(std::lround(TimeSec * RateHz))];
    };
    CHECK(At(0.5f) == anim::MotionActivity::Idle);
    CHECK(At(1.3f) == anim::MotionActivity::Starting);
    CHECK(At(2.0f) == anim::MotionActivity::Moving);
    CHECK(At(2.7f) == anim::MotionActivity::Stopping);
    CHECK(At(3.5f) == anim::MotionActivity::Idle);
    CHECK(
        anim::LabelMotionActivities(std::span<const anim::MotionRoot>{}, RateHz, anim::MotionActivityRules{}).empty()
    );

    const auto Wanted = [](core::Vec2 Current, core::Vec2 Desired) {
        return anim::WantedMotionActivity(
            anim::PredictMotionTrajectory(Current, Desired, 0.25f, 0.0f, 0.3f),
            anim::MotionActivityRules{}
        );
    };
    CHECK(Wanted(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, 0.0f}) == anim::MotionActivity::Idle);
    CHECK(Wanted(core::Vec2{0.0f, 0.0f}, core::Vec2{0.0f, -1.5f}) == anim::MotionActivity::Starting);
    CHECK(Wanted(core::Vec2{0.0f, -1.5f}, core::Vec2{0.0f, 0.0f}) == anim::MotionActivity::Stopping);
    CHECK_FALSE(Wanted(core::Vec2{0.0f, -1.5f}, core::Vec2{0.0f, -1.5f}).has_value());

    const asset::SkeletonAssetData Skeleton = MakeWalkerSkeleton();
    const anim::MotionDatabase Database = BuildWalkerDatabase(Skeleton, {WalkerClip{.SpeedMps = 1.0f}});
    CHECK(Database.Frames[20].Phase == anim::MotionActivity::Moving);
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
        anim::MotionGaitQuery{.Phase = anim::MotionActivity::Idle, .ActivityMismatchCost = 7.0f}
    );
    const f32 Matched = anim::MotionFrameCost(
        Database,
        Query,
        20,
        anim::MotionGaitQuery{.Phase = anim::MotionActivity::Moving, .ActivityMismatchCost = 7.0f}
    );
    CHECK(Mismatched == Approx(Plain + 7.0f));
    CHECK(Matched == Approx(Plain));
}
