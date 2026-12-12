#pragma once

#include <array>
#include <string>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Turn-around clips: when a moving character is asked to go the opposite way, the capsule turns within a third of a
// second and the legs have no time to follow with a walk cycle. A short captured turn plays instead; the body shows
// the clip's own turn (a little behind the capsule) and catches up by the end.
struct TurnAroundDescription {
    // Clips with their root travel and turn kept. Each turns one way; list mirrored clips too.
    std::vector<std::string> Clips;
    // The same for characters moving at RunSpeedMps or faster (empty: Clips at every speed).
    std::vector<std::string> RunClips;
    f32 RunSpeedMps = 2.6f;
    // How long a turn plays, however long the clip is.
    f32 DurationSec = 0.5f;
    // Starts above this speed when the wanted direction is at least this far from the facing.
    f32 MinSpeedMps = 0.8f;
    core::Degrees MinAngleDeg{130.0f};
    // Offsets to the pose shown before the turn (and before the walk cycle after it) halve every this many seconds.
    f32 BlendHalfLifeSec = 0.1f;
    // The turn enters its clip where the feet are closest to the pose shown, within this long from the clip's start.
    f32 EntryWindowSec = 0.3f;
    // The turn ends early once the wanted direction is this far from where it turns to.
    core::Degrees CancelAngleDeg{40.0f};
    // A foot of the clip stands while its ball is at most this high and slower than this on the clip's own ground.
    f32 ContactSpeedMps = 0.7f;
    f32 ContactHeightM = 0.07f;
    // Stride warping, off during the turn, comes back over this long after it.
    f32 StrideReturnSec = 0.25f;

    [[nodiscard]] bool IsEnabled() const noexcept {
        return !Clips.empty();
    }
};

// Carried playback of a turn-around (AnimatorRuntimeComponent).
struct TurnAroundState {
    bool Active = false;
    i32 ClipIndex = -1;
    f32 StartTimeSec = 0.0f;
    f32 ElapsedSec = 0.0f;
    // World yaw the body started from, and how far it turns (signed, positive = to the left).
    f32 StartYawRad = 0.0f;
    f32 TurnYawRad = 0.0f;
    // The pose transition fading now was started by a turn-around, so it uses BlendHalfLifeSec.
    bool OwnsTransition = false;
};

// Both feet relative to the point under the hips, in the body's facing frame, and their velocities.
struct FootPoseFeature {
    std::array<core::Vec3, 2> PositionsM{};
    std::array<core::Vec3, 2> VelocitiesMps{};
};

// Distance between two foot poses in metres; a velocity difference counts as the distance it covers in 0.1 s.
[[nodiscard]] f32 FootPoseDistanceM(const FootPoseFeature& A, const FootPoseFeature& B) noexcept;

// Angle to turn from YawRad to face Direction ([x, z]); in (-pi, pi], positive = to the left.
[[nodiscard]] f32 RemainingTurnRad(const core::Vec2& LocalDirection) noexcept;

// Yaw a clip has turned since its start, continuous for turns up to 1.5 pi the way TurnSign points.
[[nodiscard]] f32 ContinuousTurnRad(f32 YawRad, f32 StartYawRad, f32 TurnSign) noexcept;

}  // namespace plana::anim
