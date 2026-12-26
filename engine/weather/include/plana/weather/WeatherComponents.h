#pragma once

#include <optional>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::weather {

struct WeatherWriteKey;

// The weather of a scene. Sky, light, fog, wet and snowy ground, rain and snow all follow from it.
// Whole weathers to start from are prefabs: engine://prefabs/weather/.
struct WeatherComponent {
    f32 CloudCoverRatio = 0.0f;
    f32 CloudTransmittanceRatio = 0.5f;
    // The colour that light takes inside the clouds; its brightness does not count.
    core::Vec3 CloudColor{0.72f, 0.98f, 1.45f};
    f32 RainPerHourMm = 0.0f;
    f32 SnowPerHourMm = 0.0f;
    f32 FogDensityPerM = 0.0f;
    f32 DustDensityPerM = 0.0f;
    f32 WindSpeedMps = 0.0f;
    f32 LightningsPerSec = 0.0f;
    // A value that is set takes the place of what rain and snow leave on the ground.
    std::optional<f32> GroundWetnessRatio;
    std::optional<f32> PuddleFillRatio;
    std::optional<f32> SnowCoverRatio;

    f32 ChangeSec = 20.0f;

    [[nodiscard]] bool operator==(const WeatherComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WeatherTuningParams {
    static constexpr std::string_view TuningName = "weather";

    f32 GroundWetSec = 20.0f;
    f32 GroundDrySec = 150.0f;
    f32 PuddleFillSec = 70.0f;
    f32 PuddleDrySec = 300.0f;
    f32 SnowCoverSec = 90.0f;
    f32 SnowMeltSec = 150.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WeatherRuntimeComponent {
    using WriteKey = WeatherWriteKey;
    using RuntimeOf = WeatherComponent;

    bool Started = false;
    // What the scene asks for, and how long the change to it still takes.
    WeatherComponent Following{};
    f32 ChangeLeftSec = 0.0f;
    WeatherComponent Now{};

    // Gusts and spells: how strong the wind and what falls are at this moment, around 1.
    f64 AgeSec = 0.0;
    f32 GustScale = 1.0f;
    f32 SpellScale = 1.0f;

    // What the weather has left on open ground, each from 0 to 1.
    f32 GroundWetnessRatio = 0.0f;
    f32 PuddleFillRatio = 0.0f;
    f32 SnowCoverRatio = 0.0f;

    // How far a drop, a flake and the air have moved since the start, wrapped to TravelPeriodM on each axis.
    static constexpr f32 TravelPeriodM = 1024.0f;
    core::Vec3 RainTravelM{0.0f, 0.0f, 0.0f};
    core::Vec3 SnowTravelM{0.0f, 0.0f, 0.0f};
    core::Vec3 AirTravelM{0.0f, 0.0f, 0.0f};
    // The clouds of a closed sky never repeat and jump where this wraps, so it takes hours of wind to get there. Single
    // clouds repeat many times on the way.
    static constexpr f32 CloudTravelPeriodM = 360000.0f;
    core::Vec3 CloudTravelM{0.0f, 0.0f, 0.0f};
    core::Vec3 CloudVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 RainVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 SnowVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 WindVelocityMps{0.0f, 0.0f, 0.0f};

    // The latest lightning; LightningAgeSec counts on until the next.
    f32 LightningAgeSec = 1.0e6f;
    f32 LightningBearingRad = 0.0f;
    f32 LightningDistanceM = 1000.0f;
    u32 LightningSeed = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// How bright a lightning is at an age, from 0 to 1. The strokes of one lightning flicker.
[[nodiscard]] f32 LightningBrightness(f32 AgeSec, u32 Seed) noexcept;

}  // namespace plana::weather
