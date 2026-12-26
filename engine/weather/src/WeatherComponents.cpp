#include "plana/weather/WeatherComponents.h"

#include <algorithm>
#include <cmath>

namespace plana::weather {

const core::TypeDescriptor& WeatherComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WeatherComponent>(
            "The weather of the whole scene; one per scene. Clouds, sunlight, fog, rain, snow, wind and wet or snowy "
            "ground follow by themselves. Start from a prefab in engine://prefabs/weather/ (rain, storm, snow and "
            "more) and change any value, also while the game runs: rain with SnowPerHourMm 3 is sleet, a clear sky "
            "with PuddleFillRatio 1 is the street after the rain"
        )
            .Field("CloudCoverRatio", &WeatherComponent::CloudCoverRatio)
            .Describe("Share of the sky that clouds hide (0 = none, 1 = closed); they dim the sun by the same share")
            .Range(0.0, 1.0)
            .Field("CloudTransmittanceRatio", &WeatherComponent::CloudTransmittanceRatio)
            .Describe("Share of the daylight that comes through the clouds")
            .Range(0.0, 1.0)
            .Field("CloudColor", &WeatherComponent::CloudColor)
            .Describe("The color that light takes inside the clouds; its brightness does not count")
            .LinearColor()
            .Field("RainPerHourMm", &WeatherComponent::RainPerHourMm)
            .Describe("Rainfall in mm per hour (light 2, moderate 8, violent 50)")
            .AtLeast(0.0)
            .Field("SnowPerHourMm", &WeatherComponent::SnowPerHourMm)
            .Describe("Snowfall in mm of melted water per hour (light 1, heavy 5)")
            .AtLeast(0.0)
            .Field("FogDensityPerM", &WeatherComponent::FogDensityPerM)
            .Describe("Fog per meter; one sees about 3.9 / density meters far")
            .AtLeast(0.0)
            .Step(0.001)
            .Field("DustDensityPerM", &WeatherComponent::DustDensityPerM)
            .Describe("Blown sand per meter; one sees about 3.9 / density meters far")
            .AtLeast(0.0)
            .Step(0.001)
            .Field("WindSpeedMps", &WeatherComponent::WindSpeedMps)
            .Describe("Wind that this weather adds to the scene's, in meters per second")
            .AtLeast(0.0)
            .Field("LightningsPerSec", &WeatherComponent::LightningsPerSec)
            .Describe("Lightning flashes per second, on average")
            .AtLeast(0.0)
            .Field("GroundWetnessRatio", &WeatherComponent::GroundWetnessRatio)
            .Describe("Keeps open ground this wet, whatever falls (0 = dry, 1 = soaked); unset follows the rain")
            .Range(0.0, 1.0)
            .Field("PuddleFillRatio", &WeatherComponent::PuddleFillRatio)
            .Describe("Keeps the puddles this full, whatever falls (0 = none, 1 = full); unset follows the rain")
            .Range(0.0, 1.0)
            .Field("SnowCoverRatio", &WeatherComponent::SnowCoverRatio)
            .Describe(
                "Keeps this much snow on open ground, whatever falls (0 = bare, 1 = white); unset follows the snow"
            )
            .Range(0.0, 1.0)
            .Field("ChangeSec", &WeatherComponent::ChangeSec)
            .Describe("Seconds that a change of the values above takes; snow and puddles take longer to come and go")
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

const core::TypeDescriptor& WeatherTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        using Self = WeatherTuningParams;
        return core::TypeBuilder<Self>("How fast the ground follows the weather")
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
        return core::TypeBuilder<Self>("The weather at this moment, on its way to what the scene asks for")
            .Field("Started", &Self::Started)
            .Field("Following", &Self::Following)
            .Field("ChangeLeftSec", &Self::ChangeLeftSec)
            .Field("Now", &Self::Now)
            .Field("AgeSec", &Self::AgeSec)
            .Field("GustScale", &Self::GustScale)
            .Field("SpellScale", &Self::SpellScale)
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
