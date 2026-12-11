// The numbers behind the locomotion pose layers (AnimationEvaluation.h): the air pose sampled by vertical speed, the
// landing clip's fade-out, the turn that lets motion matching search its turn clips, and a pose moved one tick back
// by a clip's own step (the velocity a clip switch carries).

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "AnimationEvaluation.h"
#include "plana/core/Math.h"

namespace {

using namespace plana;
using namespace plana::anim;
using Catch::Approx;

// A path that keeps facing and travelling the way the character faces now (core::YawForwardXz(0)).
[[nodiscard]] MotionTrajectoryQuery StraightPath() {
    MotionTrajectoryQuery Trajectory;
    for (usize Index = 0; Index < Trajectory.PositionsM.size(); ++Index) {
        Trajectory.PositionsM[Index] = core::YawForwardXz(0.0f) * static_cast<f32>(Index + 1);
        Trajectory.Directions[Index] = core::YawForwardXz(0.0f);
    }
    return Trajectory;
}

// Ends the path with a step of LengthM at YawDeg from the facing.
void SetLastStep(MotionTrajectoryQuery& Trajectory, f32 YawDeg, f32 LengthM) {
    const usize Last = Trajectory.PositionsM.size() - 1;
    Trajectory.PositionsM[Last] = Trajectory.PositionsM[Last - 1] + core::YawForwardXz(glm::radians(YawDeg)) * LengthM;
}

}  // namespace

TEST_CASE("The air pose fades in after its start and follows the vertical speed", "[anim][jump]") {
    // Weight: a share of the blend time since the air pose started.
    CHECK(SampleAirPose(-0.1f, 0.2f, 0.0f, 5.0f, 6.0f).Weight == 0.0f);
    CHECK(SampleAirPose(0.05f, 0.2f, 0.0f, 5.0f, 6.0f).Weight == Approx(0.25f));
    CHECK(SampleAirPose(0.5f, 0.2f, 0.0f, 5.0f, 6.0f).Weight == 1.0f);
    // The clip runs from rising at the rise speed (its start) to falling at the fall speed (its end).
    CHECK(SampleAirPose(1.0f, 0.2f, 5.0f, 5.0f, 6.0f).ClipShare == 0.0f);
    CHECK(SampleAirPose(1.0f, 0.2f, 8.0f, 5.0f, 6.0f).ClipShare == 0.0f);
    CHECK(SampleAirPose(1.0f, 0.2f, 0.0f, 5.0f, 6.0f).ClipShare == Approx(5.0f / 11.0f));
    CHECK(SampleAirPose(1.0f, 0.2f, -0.5f, 5.0f, 6.0f).ClipShare == Approx(0.5f));
    CHECK(SampleAirPose(1.0f, 0.2f, -6.0f, 5.0f, 6.0f).ClipShare == 1.0f);
    CHECK(SampleAirPose(1.0f, 0.2f, -9.0f, 5.0f, 6.0f).ClipShare == 1.0f);
}

TEST_CASE("The landing clip plays at full weight and fades out over its end", "[anim][jump]") {
    // No landing yet.
    CHECK_FALSE(LandPoseWeight(-0.01f, 1.0f, 0.2f).has_value());
    // Touchdown, the middle, the fade-out and the end.
    CHECK(LandPoseWeight(0.0f, 1.0f, 0.2f) == 1.0f);
    CHECK(LandPoseWeight(0.5f, 1.0f, 0.2f) == 1.0f);
    REQUIRE(LandPoseWeight(0.9f, 1.0f, 0.2f).has_value());
    CHECK(LandPoseWeight(0.9f, 1.0f, 0.2f).value_or(0.0f) == Approx(0.5f));
    CHECK_FALSE(LandPoseWeight(1.0f, 1.0f, 0.2f).has_value());
    CHECK_FALSE(LandPoseWeight(1.5f, 1.0f, 0.2f).has_value());
}

TEST_CASE(
    "A path turns once its last step or a predicted facing leaves the facing by the angle",
    "[anim][motion_matching]"
) {
    MotionTrajectoryQuery Trajectory = StraightPath();
    CHECK_FALSE(TrajectoryTurns(Trajectory, 90.0f));
    // Facing ahead counts at 0 degrees: the angle itself is a turn.
    CHECK(TrajectoryTurns(Trajectory, 0.0f));

    // The last step alone: 70 degrees off turns at 60, not at 80 (a 2 m step, so its length scales the test).
    SetLastStep(Trajectory, 70.0f, 2.0f);
    CHECK(TrajectoryTurns(Trajectory, 60.0f));
    CHECK_FALSE(TrajectoryTurns(Trajectory, 80.0f));
    SetLastStep(Trajectory, -100.0f, 0.5f);
    CHECK(TrajectoryTurns(Trajectory, 90.0f));

    // No last step (standing at the end): only the facings count.
    Trajectory = StraightPath();
    const usize Last = Trajectory.PositionsM.size() - 1;
    Trajectory.PositionsM[Last] = Trajectory.PositionsM[Last - 1];
    CHECK_FALSE(TrajectoryTurns(Trajectory, 90.0f));
    CHECK(TrajectoryTurns(Trajectory, 0.0f));

    // One predicted facing 70 degrees off (not unit length: its length scales the test).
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
    // The clip turned 0.3 rad about +Y: the shown joint turns back by as much.
    CHECK(std::abs(glm::dot(Previous[0].Rotation, Turn)) == Approx(1.0f));
    CHECK(std::abs(glm::dot(Previous[1].Rotation, Turn)) == Approx(1.0f));
}
