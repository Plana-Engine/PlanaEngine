#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/FootPlacement.h"
#include "plana/core/Math.h"
#include "plana/world/Components.h"

using namespace plana;

namespace {

constexpr f32 StepDeltaSec = 1.0f / 60.0f;

// Ground for the probe: a floor at FloorY, with a step down to LowY for x below zero (the left foot's side).
struct SteppedGround {
    f64 FloorY = 0.0;
    f64 LowY = 0.0;
    std::vector<core::WorldPosition64> Probes;

    [[nodiscard]] anim::FootGroundProbe Probe() {
        return [this](const core::WorldPosition64& Origin, f64 DistanceM) {
            Probes.push_back(Origin);
            const f64 GroundY = Origin.X < 0.0 ? LowY : FloorY;
            if (Origin.Y - GroundY > DistanceM) {
                return anim::FootGroundHit{};
            }
            return anim::FootGroundHit{
                .Hit = true,
                .Position = core::WorldPosition64{Origin.X, GroundY, Origin.Z},
                .Normal = core::Vec3{0.0f, 1.0f, 0.0f},
            };
        };
    }
};

anim::LocomotionInputRuntimeComponent StandingInput() {
    anim::LocomotionInputRuntimeComponent Input{};
    Input.OnGround = true;
    Input.LocomotionSpeedMps = 0.0f;
    return Input;
}

}  // namespace

TEST_CASE("Foot Placement drops the pelvis and the lower foot onto ground the caller's rays find", "[anim][foot-ik]") {
    const world::TransformComponent Transform{};
    const anim::LocomotionInputRuntimeComponent Input = StandingInput();
    const anim::FootPlacementPose Pose{.Transform = Transform, .Input = &Input};
    const anim::FootPlacementParams Foot{};
    anim::FootPlacementRuntimeComponent FootRun{};

    SteppedGround Ground{.FloorY = 0.0, .LowY = -0.1};
    const anim::FootGroundProbe Probe = Ground.Probe();
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        anim::UpdateFootPlacement(Foot, Pose, StepDeltaSec, Probe, FootRun);
    }

    CHECK(FootRun.Active);
    CHECK(FootRun.Weight == Catch::Approx(1.0f).margin(1e-3f));
    CHECK(FootRun.PelvisHeightOffsetM == Catch::Approx(-0.1f).margin(1e-3f));
    CHECK(FootRun.LeftFootGroundModelM.y == Catch::Approx(-0.1f).margin(1e-4f));
    CHECK(FootRun.RightFootGroundModelM.y == Catch::Approx(0.0f).margin(1e-4f));
    // Rays start RayUpMarginM above the feet: heel rays and, on this flat ground, toe rays.
    REQUIRE_FALSE(Ground.Probes.empty());
    CHECK(Ground.Probes.front().Y == Catch::Approx(Foot.RayUpMarginM));
}

TEST_CASE("Foot Placement blends out off the ground or seen small and casts no rays", "[anim][foot-ik]") {
    const world::TransformComponent Transform{};
    anim::LocomotionInputRuntimeComponent Input = StandingInput();
    anim::FootPlacementPose Pose{.Transform = Transform, .Input = &Input};
    const anim::FootPlacementParams Foot{};
    anim::FootPlacementRuntimeComponent FootRun{};
    SteppedGround Ground{.FloorY = 0.0, .LowY = -0.2};
    const anim::FootGroundProbe Probe = Ground.Probe();
    for (i32 Tick = 0; Tick < 60; ++Tick) {
        anim::UpdateFootPlacement(Foot, Pose, StepDeltaSec, Probe, FootRun);
    }
    REQUIRE(FootRun.Active);

    SECTION("off the ground") {
        Input.OnGround = false;
    }
    SECTION("seen small") {
        Pose.OnlySeenSmall = true;
    }
    Ground.Probes.clear();
    for (i32 Tick = 0; Tick < 60; ++Tick) {
        anim::UpdateFootPlacement(Foot, Pose, StepDeltaSec, Probe, FootRun);
    }
    CHECK(Ground.Probes.empty());
    CHECK_FALSE(FootRun.Active);
    CHECK(FootRun.Weight < 1e-3f);
    CHECK(FootRun.PelvisHeightOffsetM == Catch::Approx(0.0f).margin(1e-3f));
}

TEST_CASE("Foot Placement lets go at once when no ray finds ground", "[anim][foot-ik]") {
    const world::TransformComponent Transform{};
    const anim::LocomotionInputRuntimeComponent Input = StandingInput();
    const anim::FootPlacementPose Pose{.Transform = Transform, .Input = &Input};
    const anim::FootPlacementParams Foot{};
    anim::FootPlacementRuntimeComponent FootRun{.Active = true, .Weight = 1.0f, .PelvisHeightOffsetM = -0.2f};

    const anim::FootGroundProbe NoGround = [](const core::WorldPosition64&, f64) {
        return anim::FootGroundHit{};
    };
    anim::UpdateFootPlacement(Foot, Pose, StepDeltaSec, NoGround, FootRun);
    CHECK(FootRun.Weight == 0.0f);
    CHECK(FootRun.PelvisHeightOffsetM == 0.0f);
}
