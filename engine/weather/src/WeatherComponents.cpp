#include "plana/weather/WeatherComponents.h"

#include <algorithm>
#include <cmath>

namespace plana::weather {

const core::TypeDescriptor& WeatherConditions::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WeatherConditions>("What a weather is made of")
            .Field("CloudCoverRatio", &WeatherConditions::CloudCoverRatio)
            .Describe("Share of the sky that clouds hide (0 = none, 1 = closed); they dim the sun by the same share")
            .Range(0.0, 1.0)
            .Field("CloudTransmittanceRatio", &WeatherConditions::CloudTransmittanceRatio)
            .Describe("Share of the daylight that comes through the clouds")
            .Range(0.0, 1.0)
            .Field("CloudColor", &WeatherConditions::CloudColor)
            .Describe("The color that light takes inside the clouds; its brightness does not count")
            .LinearColor()
            .Field("RainPerHourMm", &WeatherConditions::RainPerHourMm)
            .Describe("Rainfall in mm per hour (light 2, moderate 8, violent 50)")
            .AtLeast(0.0)
            .Field("SnowPerHourMm", &WeatherConditions::SnowPerHourMm)
            .Describe("Snowfall in mm of melted water per hour (light 1, heavy 5)")
            .AtLeast(0.0)
            .Field("FogDensityPerM", &WeatherConditions::FogDensityPerM)
            .Describe("Fog per meter; one sees about 3.9 / density meters far")
            .AtLeast(0.0)
            .Step(0.001)
            .Field("DustDensityPerM", &WeatherConditions::DustDensityPerM)
            .Describe("Blown sand per meter; one sees about 3.9 / density meters far")
            .AtLeast(0.0)
            .Step(0.001)
            .Field("WindSpeedMps", &WeatherConditions::WindSpeedMps)
            .Describe("Wind that this weather adds to the scene's, in meters per second")
            .AtLeast(0.0)
            .Field("LightningsPerSec", &WeatherConditions::LightningsPerSec)
            .Describe("Lightning flashes per second, on average")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& WeatherComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WeatherComponent>(
            "The weather of the whole scene; one per scene. Clouds, sunlight, fog, rain, snow, wind and wet or snowy "
            "ground follow by themselves. Change Kind at any time, the weather turns over ChangeSec"
        )
            .Field("Kind", &WeatherComponent::Kind)
            .Describe("What the weather is, or is turning into")
            .Field("ChangeSec", &WeatherComponent::ChangeSec)
            .Describe("Seconds until a change of Kind is complete; snow and puddles take longer to come and go")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

f32 LightningBrightness(f32 AgeSec, u32 Seed) noexcept {
    constexpr f32 LongestSec = 0.8f;
    constexpr f32 StrokeFadeSec = 0.045f;
    if (AgeSec < 0.0f || AgeSec > LongestSec) {
        return 0.0f;
    }
    const u32 StrokeCount = 1u + (Seed % 4u);
    f32 Brightness = 0.0f;
    f32 StrokeStartSec = 0.0f;
    for (u32 Stroke = 0; Stroke < StrokeCount; ++Stroke) {
        const f32 Varied = static_cast<f32>((Seed >> (4u + (Stroke * 5u))) & 31u) / 31.0f;
        if (AgeSec >= StrokeStartSec) {
            const f32 Strength = Stroke == 0u ? 1.0f : 0.35f + (0.5f * Varied);
            Brightness = std::max(Brightness, Strength * std::exp(-(AgeSec - StrokeStartSec) / StrokeFadeSec));
        }
        StrokeStartSec += 0.05f + (0.12f * Varied);
    }
    return Brightness;
}

WeatherConditions Blend(const WeatherConditions& From, const WeatherConditions& To, f32 Share) noexcept {
    return WeatherConditions{
        .CloudCoverRatio = glm::mix(From.CloudCoverRatio, To.CloudCoverRatio, Share),
        .CloudTransmittanceRatio = glm::mix(From.CloudTransmittanceRatio, To.CloudTransmittanceRatio, Share),
        .CloudColor = glm::mix(From.CloudColor, To.CloudColor, Share),
        .RainPerHourMm = glm::mix(From.RainPerHourMm, To.RainPerHourMm, Share),
        .SnowPerHourMm = glm::mix(From.SnowPerHourMm, To.SnowPerHourMm, Share),
        .FogDensityPerM = glm::mix(From.FogDensityPerM, To.FogDensityPerM, Share),
        .DustDensityPerM = glm::mix(From.DustDensityPerM, To.DustDensityPerM, Share),
        .WindSpeedMps = glm::mix(From.WindSpeedMps, To.WindSpeedMps, Share),
        .LightningsPerSec = glm::mix(From.LightningsPerSec, To.LightningsPerSec, Share),
    };
}

const WeatherConditions& WeatherTuningParams::Of(WeatherKind Kind) const noexcept {
    switch (Kind) {
        case WeatherKind::Clear:
            return Clear;
        case WeatherKind::Cloudy:
            return Cloudy;
        case WeatherKind::Overcast:
            return Overcast;
        case WeatherKind::Fog:
            return Fog;
        case WeatherKind::Rain:
            return Rain;
        case WeatherKind::Storm:
            return Storm;
        case WeatherKind::Snow:
            return Snow;
        case WeatherKind::Blizzard:
            return Blizzard;
        case WeatherKind::Sandstorm:
            return Sandstorm;
    }
    return Clear;
}

const core::TypeDescriptor& WeatherTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        using Self = WeatherTuningParams;
        return core::TypeBuilder<Self>("What each kind of weather is made of, and how fast the ground follows it")
            .Field("Clear", &Self::Clear)
            .KeepsUnnamedEntries()
            .Field("Cloudy", &Self::Cloudy)
            .KeepsUnnamedEntries()
            .Field("Overcast", &Self::Overcast)
            .KeepsUnnamedEntries()
            .Field("Fog", &Self::Fog)
            .KeepsUnnamedEntries()
            .Field("Rain", &Self::Rain)
            .KeepsUnnamedEntries()
            .Field("Storm", &Self::Storm)
            .KeepsUnnamedEntries()
            .Field("Snow", &Self::Snow)
            .KeepsUnnamedEntries()
            .Field("Blizzard", &Self::Blizzard)
            .KeepsUnnamedEntries()
            .Field("Sandstorm", &Self::Sandstorm)
            .KeepsUnnamedEntries()
            .Field("GroundWetSec", &Self::GroundWetSec)
            .Describe("Seconds of rain until dry ground is wet")
            .AtLeast(0.1)
            .Field("GroundDrySec", &Self::GroundDrySec)
            .Describe("Seconds without rain until wet ground is dry")
            .AtLeast(0.1)
            .Field("PuddleFillSec", &Self::PuddleFillSec)
            .Describe("Seconds of rain until the puddles are full")
            .AtLeast(0.1)
            .Field("PuddleDrySec", &Self::PuddleDrySec)
            .Describe("Seconds without rain until full puddles are gone")
            .AtLeast(0.1)
            .Field("SnowCoverSec", &Self::SnowCoverSec)
            .Describe("Seconds of snowfall until open ground is white")
            .AtLeast(0.1)
            .Field("SnowMeltSec", &Self::SnowMeltSec)
            .Describe("Seconds without snowfall until white ground is bare; rain melts it twice as fast")
            .AtLeast(0.1)
            .Build();
    }();
    return Descriptor;
}

const core::TypeDescriptor& WeatherRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        using Self = WeatherRuntimeComponent;
        return core::TypeBuilder<Self>("The weather at this moment, between two kinds or settled")
            .Field("Started", &Self::Started)
            .Field("ChangingTo", &Self::ChangingTo)
            .Field("ChangeElapsedSec", &Self::ChangeElapsedSec)
            .Field("ChangedFrom", &Self::ChangedFrom)
            .Field("Now", &Self::Now)
            .Field("GroundWetnessRatio", &Self::GroundWetnessRatio)
            .Field("PuddleFillRatio", &Self::PuddleFillRatio)
            .Field("SnowCoverRatio", &Self::SnowCoverRatio)
            .Field("RainTravelM", &Self::RainTravelM)
            .Field("SnowTravelM", &Self::SnowTravelM)
            .Field("AirTravelM", &Self::AirTravelM)
            .Field("CloudTravelM", &Self::CloudTravelM)
            .Field("CloudVelocityMps", &Self::CloudVelocityMps)
            .Field("RainVelocityMps", &Self::RainVelocityMps)
            .Field("SnowVelocityMps", &Self::SnowVelocityMps)
            .Field("WindVelocityMps", &Self::WindVelocityMps)
            .Field("LightningAgeSec", &Self::LightningAgeSec)
            .Field("LightningBearingRad", &Self::LightningBearingRad)
            .Field("LightningDistanceM", &Self::LightningDistanceM)
            .Field("LightningSeed", &Self::LightningSeed)
            .Build();
    }();
    return Descriptor;
}

}  // namespace plana::weather
