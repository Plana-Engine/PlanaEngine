#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

#include "plana/core/Types.h"

// Physical light units (AGENTS.md rule 20), the same conventions as Unreal and Bevy:
// DirectionalLight in lux, PointLight / SpotLight in lumens, Environment sky / IBL in cd/m2 (nits), and the
// camera exposure as EV100. Reference values below are typical real-world numbers to start from.
namespace plana::world::light_units {

// Directional light illuminance (lux).
constexpr f32 DirectSunLux = 100000.0f;
constexpr f32 OvercastDayLux = 1000.0f;
constexpr f32 OfficeLux = 400.0f;
constexpr f32 TwilightLux = 10.0f;
constexpr f32 FullMoonLux = 0.3f;

// Point / spot luminous power (lumens).
constexpr f32 CandleLm = 12.0f;
constexpr f32 HouseholdBulbLm = 800.0f;
constexpr f32 StageWashLm = 1000.0f;
constexpr f32 StageMovingHeadLm = 30000.0f;

// Camera exposure (EV100; higher = darker image).
constexpr f32 SunnyDayEv100 = 14.5f;
constexpr f32 OvercastEv100 = 12.0f;
constexpr f32 IndoorEv100 = 8.0f;
constexpr f32 NightStageEv100 = 5.0f;

// Linear multiplier applied to every light value before shading: 1 / (1.2 * 2^EV100) (ISO 100, K = 12.5).
[[nodiscard]] inline f32 ExposureFromEv100(f32 Ev100) noexcept {
    return 1.0f / (1.2f * std::exp2(Ev100));
}

// Luminous intensity (cd) of a point or spot light with IntensityLm lumens.
[[nodiscard]] inline f32 CandelaFromLumens(f32 Lumens) noexcept {
    return Lumens / (4.0f * std::numbers::pi_v<f32>);
}

// A fixture datasheet gives lumens emitted inside its cone; SpotLightComponent::IntensityLm is the lumens of an
// equivalent point light (cone-independent). Keeps the datasheet's on-axis candela for the given outer half-angle.
[[nodiscard]] inline f32 SpotLumensFromFixtureLumens(f32 FixtureLumens, f32 OuterHalfAngleDeg) noexcept {
    const f32 HalfAngle = std::clamp(OuterHalfAngleDeg, 0.5f, 89.0f) * (std::numbers::pi_v<f32> / 180.0f);
    return 2.0f * FixtureLumens / (1.0f - std::cos(HalfAngle));
}

}  // namespace plana::world::light_units
