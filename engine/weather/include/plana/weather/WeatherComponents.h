#pragma once

#include <optional>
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

    // A value that is set takes the place of the kind's own.
    std::optional<f32> CloudCoverRatio;
    std::optional<f32> CloudTransmittanceRatio;
    std::optional<core::Vec3> CloudColor;
    std::optional<f32> RainPerHourMm;
    std::optional<f32> SnowPerHourMm;
    std::optional<f32> FogDensityPerM;
    std::optional<f32> DustDensityPerM;
    std::optional<f32> WindSpeedMps;
    std::optional<f32> LightningsPerSec;
    // A value that is set takes the place of what rain and snow leave on the ground.
    std::optional<f32> GroundWetnessRatio;
    std::optional<f32> PuddleFillRatio;
    std::optional<f32> SnowCoverRatio;

    [[nodiscard]] bool operator==(const WeatherComponent&) const = default;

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

    [[nodiscard]] bool operator==(const WeatherConditions&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The kind's own conditions with the values that the scene sets.
[[nodiscard]] WeatherConditions ApplySetValues(const WeatherConditions& OfKind, const WeatherComponent& Scene) noexcept;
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
        .FogDensityPerM = 0.045f,
        .WindSpeedMps = 0.8f,
    };
    WeatherConditions Rain{
        .CloudCoverRatio = 1.0f,
        .CloudTransmittanceRatio = 0.4f,
        .CloudColor = {0.60f, 1.00f, 1.65f},
        .RainPerHourMm = 8.0f,
        .FogDensityPerM = 0.005f,
        .WindSpeedMps = 2.5f,
    };
    WeatherConditions Storm{
        .CloudCoverRatio = 1.0f,
        .CloudTransmittanceRatio = 0.12f,
        .CloudColor = {0.50f, 0.96f, 1.85f},
        .RainPerHourMm = 40.0f,
        .FogDensityPerM = 0.006f,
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
        .FogDensityPerM = 0.03f,
        .WindSpeedMps = 12.0f,
    };
    WeatherConditions Sandstorm{
        .CloudCoverRatio = 1.0f,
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
    WeatherComponent Following{};
    // How far the change of kind has come, from 0 to 1.
    f32 ChangeFraction = 1.0f;
    WeatherConditions ChangedFrom{};
    WeatherConditions Now{};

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
