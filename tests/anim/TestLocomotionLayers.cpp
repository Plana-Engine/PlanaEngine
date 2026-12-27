#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "AnimationEvaluation.h"
#include "TestValueOf.h"
#include "plana/core/Math.h"

namespace {

using namespace plana;
using namespace plana::anim;
using Catch::Approx;

[[nodiscard]] MotionTrajectoryQuery StraightPath() {
    MotionTrajectoryQuery Trajectory;
    for (usize Index = 0; Index < Trajectory.PositionsM.size(); ++Index) {
        Trajectory.PositionsM[Index] = core::YawForwardXz(0.0f) * static_cast<f32>(Index + 1);
        Trajectory.Directions[Index] = core::YawForwardXz(0.0f);
    }
    return Trajectory;
}

void SetLastStep(MotionTrajectoryQuery& Trajectory, f32 YawDeg, f32 LengthM) {
    const usize Last = Trajectory.PositionsM.size() - 1;
    Trajectory.PositionsM[Last] = Trajectory.PositionsM[Last - 1] + core::YawForwardXz(glm::radians(YawDeg)) * LengthM;
}

}  // namespace

TEST_CASE("The air pose fades in after its start and follows the vertical speed", "[anim][jump]") {
    CHECK(ComputeAirPoseBlend(-0.1f, 0.2f, 0.0f, 5.0f, 6.0f).Weight == 0.0f);
    CHECK(ComputeAirPoseBlend(0.05f, 0.2f, 0.0f, 5.0f, 6.0f).Weight == Approx(0.25f));
    CHECK(ComputeAirPoseBlend(0.5f, 0.2f, 0.0f, 5.0f, 6.0f).Weight == 1.0f);
    CHECK(ComputeAirPoseBlend(1.0f, 0.2f, 5.0f, 5.0f, 6.0f).NormalizedClipTime == 0.0f);
    CHECK(ComputeAirPoseBlend(1.0f, 0.2f, 8.0f, 5.0f, 6.0f).NormalizedClipTime == 0.0f);
    CHECK(ComputeAirPoseBlend(1.0f, 0.2f, 0.0f, 5.0f, 6.0f).NormalizedClipTime == Approx(5.0f / 11.0f));
    CHECK(ComputeAirPoseBlend(1.0f, 0.2f, -0.5f, 5.0f, 6.0f).NormalizedClipTime == Approx(0.5f));
    CHECK(ComputeAirPoseBlend(1.0f, 0.2f, -6.0f, 5.0f, 6.0f).NormalizedClipTime == 1.0f);
    CHECK(ComputeAirPoseBlend(1.0f, 0.2f, -9.0f, 5.0f, 6.0f).NormalizedClipTime == 1.0f);
}

TEST_CASE("The landing clip plays at full weight and fades out over its end", "[anim][jump]") {
    CHECK_FALSE(LandPoseWeight(-0.01f, 1.0f, 0.2f).has_value());
    CHECK(LandPoseWeight(0.0f, 1.0f, 0.2f) == 1.0f);
    CHECK(LandPoseWeight(0.5f, 1.0f, 0.2f) == 1.0f);
    REQUIRE(LandPoseWeight(0.9f, 1.0f, 0.2f).has_value());
    CHECK(plana::test::ValueOf(LandPoseWeight(0.9f, 1.0f, 0.2f)) == Approx(0.5f));
    CHECK_FALSE(LandPoseWeight(1.0f, 1.0f, 0.2f).has_value());
    CHECK_FALSE(LandPoseWeight(1.5f, 1.0f, 0.2f).has_value());
}

TEST_CASE(
    "A path turns once its last step or a predicted facing leaves the facing by the angle",
    "[anim][motion_matching]"
) {
    MotionTrajectoryQuery Trajectory = StraightPath();
    CHECK_FALSE(TrajectoryTurns(Trajectory, 90.0f));
    CHECK(TrajectoryTurns(Trajectory, 0.0f));

    SetLastStep(Trajectory, 70.0f, 2.0f);
    CHECK(TrajectoryTurns(Trajectory, 60.0f));
    CHECK_FALSE(TrajectoryTurns(Trajectory, 80.0f));
    SetLastStep(Trajectory, -100.0f, 0.5f);
    CHECK(TrajectoryTurns(Trajectory, 90.0f));

    Trajectory = StraightPath();
    const usize Last = Trajectory.PositionsM.size() - 1;
    Trajectory.PositionsM[Last] = Trajectory.PositionsM[Last - 1];
    CHECK_FALSE(TrajectoryTurns(Trajectory, 90.0f));
    CHECK(TrajectoryTurns(Trajectory, 0.0f));

    Trajectory.Directions[2] = core::YawForwardXz(glm::radians(70.0f)) * 2.0f;
    CHECK(TrajectoryTurns(Trajectory, 60.0f));
    CHECK_FALSE(TrajectoryTurns(Trajectory, 80.0f));
}

TEST_CASE("Turn clips are excluded by name, every other clip is searched", "[anim][motion_matching]") {
    const std::vector<std::string> Clips{"walk", "pivot", "run", "pivot_run"};
    const std::vector<std::string> TurnClips{"pivot_run", "pivot"};
    std::vector<u8> Excluded{7, 7, 7, 7, 7, 7};
    ExcludeTurnClips(Clips, TurnClips, Excluded);
    CHECK(Excluded == std::vector<u8>{0, 1, 0, 1});
    ExcludeTurnClips(Clips, {}, Excluded);
    CHECK(Excluded == std::vector<u8>{0, 0, 0, 0});
}

TEST_CASE("A clip stays on its keys' line in a short span between two long ones", "[anim][clip]") {
    constexpr f32 ShortSpanSec = 1.0f / 30.0f;
    const auto SampleX = [](const std::vector<f32>& TimesSec, const std::vector<f32>& ValuesM, f32 TimeSec) {
        asset::SkeletonAssetData Skeleton;
        Skeleton.Joints.push_back({.Name = "Root"});
        asset::AnimationAssetData Clip;
        Clip.DurationSec = TimesSec.back();
        Clip.KeyframeTimes = TimesSec;
        for (const f32 ValueM : ValuesM) {
            Clip.KeyframeValues.insert(Clip.KeyframeValues.end(), {ValueM, 0.0f, 0.0f});
        }
        asset::AnimationChannelBinaryDescription Channel{};
        Channel.TargetProperty = asset::AnimationTargetProperty::Translation;
        Channel.Interpolation = asset::AnimationInterpolation::Linear;
        Channel.SampleCount = static_cast<u32>(TimesSec.size());
        Clip.Channels.push_back(Channel);
        std::vector<JointLocalTransform> Pose;
        SampleAnimationClip(Skeleton, Clip, TimeSec, false, Pose);
        REQUIRE(Pose.size() == 1u);
        return Pose[0].Translation.x;
    };
    // The cooker keeps no key where the motion is straight, so its keys lie seconds or one frame apart.
    const std::vector<f32> Uneven{0.0f, 1.0f, 1.0f + ShortSpanSec, 2.0f + ShortSpanSec};
    CHECK(SampleX(Uneven, {0.0f, 1.0f, 1.1f, 0.0f}, 1.0f + ShortSpanSec * 0.5f) == Approx(1.05f).margin(0.02));

    // Even keys curve as Catmull-Rom does, at the ends too.
    const std::vector<f32> Even{0.0f, ShortSpanSec, 2.0f * ShortSpanSec, 3.0f * ShortSpanSec};
    CHECK(SampleX(Even, {0.0f, 1.0f, 1.0f, 0.0f}, ShortSpanSec * 1.5f) == Approx(1.125f).margin(1e-3));
    CHECK(SampleX(Even, {0.0f, 1.0f, 3.0f, 0.0f}, ShortSpanSec * 0.5f) == Approx(0.375f).margin(1e-3));
}

TEST_CASE("A pose steps back by a clip's own motion over a tick", "[anim][inertialization]") {
    const core::Quat Turn = glm::angleAxis(0.3f, core::Vec3{0.0f, 1.0f, 0.0f});
    const std::vector<JointLocalTransform> Before{
        {.Translation = core::Vec3{1.0f, 0.0f, 0.0f}, .Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f}},
        {.Translation = core::Vec3{0.0f, 2.0f, 0.0f}, .Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f}},
    };
    const std::vector<JointLocalTransform> Now{
        {.Translation = core::Vec3{1.5f, 0.0f, 0.0f}, .Rotation = Turn},
        {.Translation = core::Vec3{0.0f, 2.0f, 0.25f}, .Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f}},
    };
    const std::vector<JointLocalTransform> Shown{
        {.Translation = core::Vec3{4.0f, 1.0f, 0.0f}, .Rotation = Turn * Turn},
        {.Translation = core::Vec3{0.0f, 0.0f, 3.0f}, .Rotation = Turn},
    };
    std::vector<JointLocalTransform> Previous;
    StepPoseBack(Now, Before, Shown, Previous);
    REQUIRE(Previous.size() == 2);
    CHECK(Previous[0].Translation.x == Approx(3.5f));
    CHECK(Previous[0].Translation.y == Approx(1.0f));
    CHECK(Previous[1].Translation.z == Approx(2.75f));
    CHECK(std::abs(glm::dot(Previous[0].Rotation, Turn)) == Approx(1.0f));
    CHECK(std::abs(glm::dot(Previous[1].Rotation, Turn)) == Approx(1.0f));
}
