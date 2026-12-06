#pragma once

// Where and how the Third Person Sample player is driven in the motion scenarios: the motion quality metrics
// (TestMotionQuality.cpp) and the review movies of the same moves (TestMotionReviewMovies.cpp) share these, so a clip
// shows exactly the motion the numbers measure.

#include <glm/vec3.hpp>

#include "ThirdPersonSampleSession.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::test::motion_scenarios {

// An open, flat lane of the sample scene (scripts/build_third_person_sample_scene.py keeps x < -12 empty).
inline constexpr f64 LaneXM = -20.0;
inline constexpr f64 LaneStartZM = -24.0;
// Must match the side stations in scripts/build_third_person_sample_scene.py (build_side_stations: 0.2 m steps from
// z = 3 to the landing at 1.2 m; build_slope_station: the 20 degree slope at x = 15 up to 1.5 m at z = 12).
inline constexpr f64 StairsXM = 7.0;
inline constexpr f64 StairsLandingTopM = 1.2;
inline constexpr f64 SlopeXM = 15.0;
inline constexpr f64 SlopeTopM = 1.5;
inline constexpr f64 SlopeTopZM = 12.0;

inline constexpr core::Vec2 StickForward{0.0f, 1.0f};
inline constexpr core::Vec2 StickBack{0.0f, -1.0f};
inline constexpr core::Vec2 StickRight{1.0f, 0.0f};

// Stick input held for a number of ticks.
struct StickHold {
    i32 Ticks = 0;
    core::Vec2 MoveAxis{0.0f, 0.0f};
    bool Sprint = false;
};

// Puts the player at Position facing YawDeg with the camera behind it, and lets it stand still for a second.
inline void StartScenario(ThirdPersonSampleSession& Session, const glm::dvec3& Position, f32 YawDeg) {
    Session.SetCamera(YawDeg, 15.0f);
    Session.PlacePlayer(core::WorldPosition64{Position.x, Position.y, Position.z}, YawDeg);
    Session.Step(60);
}

}  // namespace plana::test::motion_scenarios
