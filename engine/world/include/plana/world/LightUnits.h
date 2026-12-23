#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

#include "plana/core/Types.h"

namespace plana::world::light_units {

constexpr f32 DirectSunLux = 100000.0f;
constexpr f32 OvercastDayLux = 1000.0f;
constexpr f32 OfficeLux = 400.0f;
constexpr f32 TwilightLux = 10.0f;
constexpr f32 FullMoonLux = 0.3f;

constexpr f32 CandleLm = 12.0f;
constexpr f32 HouseholdBulbLm = 800.0f;
constexpr f32 StageWashLm = 1000.0f;
constexpr f32 StageMovingHeadLm = 30000.0f;

constexpr f32 SunnyDayEv100 = 14.5f;
constexpr f32 OvercastEv100 = 12.0f;
constexpr f32 IndoorEv100 = 8.0f;
constexpr f32 NightStageEv100 = 5.0f;

[[nodiscard]] inline f32 ExposureFromEv100(f32 Ev100) noexcept {
    return 1.0f / (1.2f * std::exp2(Ev100));
}

[[nodiscard]] inline f32 CandelaFromLumens(f32 Lumens) noexcept {
    return Lumens / (4.0f * std::numbers::pi_v<f32>);
}

// Luminance of a surface that sends its light evenly, like paper, from its whole area.
[[nodiscard]] inline f32 NitsFromLumens(f32 Lumens, f32 AreaM2) noexcept {
    return Lumens / (std::numbers::pi_v<f32> * AreaM2);
}

[[nodiscard]] inline f32 SpotLumensFromFixtureLumens(f32 FixtureLumens, f32 OuterHalfAngleDeg) noexcept {
    const f32 HalfAngle = std::clamp(OuterHalfAngleDeg, 0.5f, 89.0f) * (std::numbers::pi_v<f32> / 180.0f);
    return 2.0f * FixtureLumens / (1.0f - std::cos(HalfAngle));
}

}  // namespace plana::world::light_units
