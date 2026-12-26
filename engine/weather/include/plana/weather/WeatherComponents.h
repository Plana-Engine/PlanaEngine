#pragma once

#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::weather {

struct WeatherWriteKey;

enum class WeatherKind : u8 {
    Clear,
    Cloudy,
    Overcast,
    Fog,
    Rain,
    Storm,
    Snow,
    Blizzard,
    Sandstorm,
};

// The weather of a scene. Sky, light, fog, wet and snowy ground, rain and snow all follow from it.
struct WeatherComponent {
    WeatherKind Kind = WeatherKind::Clear;
    f32 ChangeSec = 20.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What a kind of weather is made of. A change from one kind to another moves every value.
struct WeatherConditions {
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

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] WeatherConditions Blend(const WeatherConditions& From, const WeatherConditions& To, f32 Share) noexcept;

struct WeatherTuningParams {
    static constexpr std::string_view TuningName = "weather";

    WeatherConditions Clear{};
    WeatherConditions Cloudy{.CloudCoverRatio = 0.55f, .CloudTransmittanceRatio = 0.5f, .WindSpeedMps = 1.0f};
    WeatherConditions Overcast{.CloudCoverRatio = 1.0f, .CloudTransmittanceRatio = 0.5f, .WindSpeedMps = 1.0f};
    WeatherConditions Fog{
        .CloudCoverRatio = 1.0f,
        .CloudTransmittanceRatio = 0.75f,
        .CloudColor = {0.70f, 1.00f, 1.50f},
        .FogDensityPerM = 0.032f
    };
    WeatherConditions Rain{
        .CloudCoverRatio = 1.0f,
        .CloudTransmittanceRatio = 0.4f,
        .CloudColor = {0.60f, 1.00f, 1.65f},
        .RainPerHourMm = 8.0f,
        .FogDensityPerM = 0.0015f,
        .WindSpeedMps = 2.5f,
    };
    WeatherConditions Storm{
        .CloudCoverRatio = 1.0f,
        .CloudTransmittanceRatio = 0.17f,
        .CloudColor = {0.50f, 0.96f, 1.85f},
        .RainPerHourMm = 40.0f,
        .FogDensityPerM = 0.007f,
        .WindSpeedMps = 8.0f,
        .LightningsPerSec = 0.1f,
    };
    WeatherConditions Snow{
        .CloudCoverRatio = 1.0f,
        .CloudTransmittanceRatio = 0.72f,
        .CloudColor = {0.82f, 1.00f, 1.32f},
        .SnowPerHourMm = 2.0f,
        .FogDensityPerM = 0.005f,
        .WindSpeedMps = 0.7f,
    };
    WeatherConditions Blizzard{
        .CloudCoverRatio = 1.0f,
        .CloudTransmittanceRatio = 0.55f,
        .CloudColor = {0.80f, 1.00f, 1.36f},
        .SnowPerHourMm = 8.0f,
        .FogDensityPerM = 0.05f,
        .WindSpeedMps = 9.0f,
    };
    WeatherConditions Sandstorm{
        .CloudCoverRatio = 0.89f,
        .CloudTransmittanceRatio = 0.4f,
        .CloudColor = {1.55f, 0.95f, 0.42f},
        .DustDensityPerM = 0.07f,
        .WindSpeedMps = 12.0f,
    };

    f32 GroundWetSec = 20.0f;
    f32 GroundDrySec = 150.0f;
    f32 PuddleFillSec = 70.0f;
    f32 PuddleDrySec = 300.0f;
    f32 SnowCoverSec = 90.0f;
    f32 SnowMeltSec = 150.0f;

    [[nodiscard]] const WeatherConditions& Of(WeatherKind Kind) const noexcept;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WeatherRuntimeComponent {
    using WriteKey = WeatherWriteKey;
    using RuntimeOf = WeatherComponent;

    bool Started = false;
    WeatherKind ChangingTo = WeatherKind::Clear;
    f32 ChangeElapsedSec = 0.0f;
    WeatherConditions ChangedFrom{};
    WeatherConditions Now{};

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
