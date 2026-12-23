#pragma once

#include <array>
#include <string>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::anim {

struct TurnAroundDescription {
    std::vector<std::string> Clips;
    std::vector<std::string> RunClips;
    f32 RunSpeedMps = 2.6f;
    f32 DurationSec = 0.5f;
    f32 MinSpeedMps = 0.8f;
    core::Degrees MinAngleDeg{130.0f};
    f32 BlendHalfLifeSec = 0.1f;
    f32 EntryWindowSec = 0.3f;
    core::Degrees CancelAngleDeg{40.0f};
    f32 ContactSpeedMps = 0.7f;
    f32 ContactHeightM = 0.07f;
    f32 StrideReturnSec = 0.25f;

    std::vector<std::string> StandingClips;
    core::Degrees StandingMinAngleDeg{60.0f};
    f32 StandingPlaybackScale = 1.2f;
    f32 StandingFollowDegPerSec = 360.0f;
    core::Degrees StandingMaxTwistDeg{60.0f};
    f32 StandingReturnHalfLifeSec = 0.08f;

    core::Degrees RunningHipsMaxTurnDeg{0.0f};
    f32 RunningHipsStartSpeedMps = 1.8f;
    f32 RunningHipsFullSpeedMps = 3.0f;

    [[nodiscard]] bool IsEnabled() const noexcept {
        return !Clips.empty() || !StandingClips.empty();
    }
};

struct TurnAroundState {
    bool Active = false;
    i32 ClipIndex = -1;
    f32 StartTimeSec = 0.0f;
    f32 ElapsedSec = 0.0f;
    f32 DurationSec = 0.0f;
    bool Standing = false;
    f32 StartYawRad = 0.0f;
    f32 TurnYawRad = 0.0f;
    bool OwnsTransition = false;
};

// Where the hips point while they do not follow the facing: standing until a step, running toward the move.
struct StanceState {
    bool Held = false;
    bool Stepped = false;
    f32 YawRad = 0.0f;
};

struct FootPoseFeature {
    std::array<core::Vec3, 2> PositionsM{};
    std::array<core::Vec3, 2> VelocitiesMps{};
};

[[nodiscard]] f32 FootPoseDistanceM(const FootPoseFeature& A, const FootPoseFeature& B) noexcept;

[[nodiscard]] f32 RemainingTurnRad(const core::Vec2& LocalDirection) noexcept;

[[nodiscard]] f32 ContinuousTurnRad(f32 YawRad, f32 StartYawRad, f32 TurnSign) noexcept;

}  // namespace plana::anim
