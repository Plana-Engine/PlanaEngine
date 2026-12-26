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

namespace {

// A set value is described once, by the condition it replaces, so the two cannot drift apart.
void DescribeSetValuesAsConditions(core::TypeDescriptor& Weather) {
    const core::TypeDescriptor& Conditions = WeatherConditions::DescribeType();
    const WeatherConditions Defaults{};
    for (core::FieldDescriptor& Set : Weather.Fields) {
        const core::FieldDescriptor* const Replaced =
            Set.ValueWhenSet.has_value() ? Conditions.FindField(Set.JsonKey) : nullptr;
        if (Replaced == nullptr) {
            continue;
        }
        Set.Description = Replaced->Description;
        Set.Flags = Replaced->Flags;
        Set.Minimum = Replaced->Minimum;
        Set.Maximum = Replaced->Maximum;
        Set.Step = Replaced->Step;
        Set.SliderMinimum = Replaced->SliderMinimum;
        Set.SliderMaximum = Replaced->SliderMaximum;
        Set.ValueWhenSet = Replaced->ReadJson(&Defaults, core::FieldFilter::Saved);
    }
}

core::TypeDescriptor DescribeWeather() {
    using Self = WeatherComponent;
    core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "The weather of the whole scene; one per scene. Clouds, sunlight, fog, rain, snow, wind and wet or snowy "
            "ground follow by themselves. Kind gives every value, and a value set here takes the place of the Kind's: "
            "Rain with SnowPerHourMm 2 is sleet, Clear with PuddleFillRatio 1 is the street after the rain. Change "
            "Kind at any time, the weather turns over ChangeSec; a value that changes alone counts at once"
        )
            .Field("Kind", &Self::Kind)
            .Describe("What the weather is, or is turning into")
            .Field("ChangeSec", &Self::ChangeSec)
            .Describe("Seconds until a change of Kind is complete; snow and puddles take longer to come and go")
            .AtLeast(0.0)
            .Field("CloudCoverRatio", &Self::CloudCoverRatio)
            .Field("CloudTransmittanceRatio", &Self::CloudTransmittanceRatio)
            .Field("CloudColor", &Self::CloudColor)
            .Field("RainPerHourMm", &Self::RainPerHourMm)
            .Field("SnowPerHourMm", &Self::SnowPerHourMm)
            .Field("FogDensityPerM", &Self::FogDensityPerM)
            .Field("DustDensityPerM", &Self::DustDensityPerM)
            .Field("WindSpeedMps", &Self::WindSpeedMps)
            .Field("LightningsPerSec", &Self::LightningsPerSec)
            .Field("GroundWetnessRatio", &Self::GroundWetnessRatio)
            .Describe("Keeps open ground this wet, whatever falls (0 = dry, 1 = soaked)")
            .Range(0.0, 1.0)
            .Field("PuddleFillRatio", &Self::PuddleFillRatio)
            .Describe("Keeps the puddles this full, whatever falls (0 = none, 1 = full)")
            .Range(0.0, 1.0)
            .Field("SnowCoverRatio", &Self::SnowCoverRatio)
            .Describe("Keeps this much snow on open ground, whatever falls (0 = bare, 1 = white)")
            .Range(0.0, 1.0)
            .Build();
    DescribeSetValuesAsConditions(Descriptor);
    return Descriptor;
}

}  // namespace

const core::TypeDescriptor& WeatherComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = DescribeWeather();
    return Descriptor;
}

WeatherConditions ApplySetValues(const WeatherConditions& OfKind, const WeatherComponent& Scene) noexcept {
    return WeatherConditions{
        .CloudCoverRatio = Scene.CloudCoverRatio.value_or(OfKind.CloudCoverRatio),
        .CloudTransmittanceRatio = Scene.CloudTransmittanceRatio.value_or(OfKind.CloudTransmittanceRatio),
        .CloudColor = Scene.CloudColor.value_or(OfKind.CloudColor),
        .RainPerHourMm = Scene.RainPerHourMm.value_or(OfKind.RainPerHourMm),
        .SnowPerHourMm = Scene.SnowPerHourMm.value_or(OfKind.SnowPerHourMm),
        .FogDensityPerM = Scene.FogDensityPerM.value_or(OfKind.FogDensityPerM),
        .DustDensityPerM = Scene.DustDensityPerM.value_or(OfKind.DustDensityPerM),
        .WindSpeedMps = Scene.WindSpeedMps.value_or(OfKind.WindSpeedMps),
        .LightningsPerSec = Scene.LightningsPerSec.value_or(OfKind.LightningsPerSec),
    };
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
            .Field("Following", &Self::Following)
            .Field("ChangeFraction", &Self::ChangeFraction)
            .Field("ChangedFrom", &Self::ChangedFrom)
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
