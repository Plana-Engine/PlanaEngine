#include "plana/weather/Weather.h"

#include <algorithm>
#include <numbers>
#include <optional>

#include "WeatherWriteKey.h"
#include "plana/weather/WeatherComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::weather {

namespace {

using UpdateWorld = world::SystemWorld<
    world::Reads<WeatherComponent, WeatherTuningParams, world::EnvironmentComponent, world::FixedTime>,
    world::Writes<WeatherRuntimeComponent>>;

constexpr f32 RainFallSpeedMps = 8.0f;
constexpr f32 SnowFallSpeedMps = 1.2f;
constexpr f32 SettledPuddleFill = 0.8f;
constexpr f32 NearestLightningM = 700.0f;
constexpr f32 FarthestLightningM = 3500.0f;

[[nodiscard]] f32 MoveToward(f32 Value, f32 Target, f32 Step) {
    return Value < Target ? std::min(Value + Step, Target) : std::max(Value - Step, Target);
}

[[nodiscard]] f32 WrapTravel(f32 Value) {
    constexpr f32 PeriodM = WeatherRuntimeComponent::TravelPeriodM;
    return Value - (PeriodM * std::floor(Value / PeriodM));
}

void Travel(core::Vec3& TravelM, const core::Vec3& VelocityMps, f32 DeltaSec) {
    TravelM += VelocityMps * DeltaSec;
    TravelM = {WrapTravel(TravelM.x), WrapTravel(TravelM.y), WrapTravel(TravelM.z)};
}

// Wanders between -1 and 1, from 0 at the start, and turns about once in PeriodSec.
[[nodiscard]] f32 Wander(f64 AgeSec, f64 PeriodSec, u64 Seed) {
    const f64 Turns = AgeSec / PeriodSec;
    const f64 Turn = std::floor(Turns);
    const auto At = [Seed](u64 Index) {
        return Index == 0u ? 0.0f : core::RandomStream::FromKeys({Seed, Index}).NextFloatInRange(-1.0f, 1.0f);
    };
    const u64 Index = static_cast<u64>(Turn);
    return glm::mix(At(Index), At(Index + 1u), glm::smoothstep(0.0f, 1.0f, static_cast<f32>(Turns - Turn)));
}

// Measured winds swing by about a quarter around their mean, in gusts of a few seconds on slower swells, and rise more
// than they drop. Rain comes in spells of about a minute, heavier in the gusts that carry it down.
void ChangeStrength(WeatherRuntimeComponent& Weather, f32 GustStrength) {
    const f64 AgeSec = Weather.AgeSec;
    const f32 Gust =
        (0.3f * Wander(AgeSec, 2.7, 51u)) + (0.45f * Wander(AgeSec, 8.0, 52u)) + (0.4f * Wander(AgeSec, 29.0, 53u));
    const f32 Spell = (0.6f * Wander(AgeSec, 43.0, 54u)) + (0.3f * Wander(AgeSec, 13.0, 55u));
    Weather.GustScale = std::exp(GustStrength * Gust);
    Weather.SpellScale = std::exp(0.6f * (Spell + (0.4f * Gust)));
}

// Rain washes away its share of the snow, so sleet leaves slush.
[[nodiscard]] f32 LastingSnowCover(const WeatherConditions& Conditions) {
    const f32 Snow = Conditions.SnowPerHourMm;
    return Snow > 0.0f ? Snow / (Snow + Conditions.RainPerHourMm) : 0.0f;
}

// The state long after a weather began: how a scene starts, and what the paused Editor shows.
void Settle(WeatherRuntimeComponent& Weather, const WeatherComponent& Wanted, const WeatherConditions& Conditions) {
    Weather.Following = Wanted;
    Weather.ChangeFraction = 1.0f;
    Weather.Now = Conditions;
    Weather.ChangedFrom = Conditions;
    const bool Rains = Conditions.RainPerHourMm > 0.0f;
    Weather.GroundWetnessRatio = Wanted.GroundWetnessRatio.value_or(Rains ? 1.0f : 0.0f);
    Weather.PuddleFillRatio = Wanted.PuddleFillRatio.value_or(Rains ? SettledPuddleFill : 0.0f);
    Weather.SnowCoverRatio = Wanted.SnowCoverRatio.value_or(LastingSnowCover(Conditions));
}

void ChangeGround(WeatherRuntimeComponent& Weather, const WeatherTuningParams& Tuning, f32 DeltaSec) {
    const WeatherComponent& Wanted = Weather.Following;
    const bool Rains = Weather.Now.RainPerHourMm > 0.1f;
    const bool Snows = Weather.Now.SnowPerHourMm > 0.1f;
    const f32 MeltingRate = (Rains ? 2.0f : 1.0f) / Tuning.SnowMeltSec;
    const bool Melts = !Snows && Weather.SnowCoverRatio > 0.0f;
    const bool GetsWet = Rains || Melts;
    // A set value is reached when the change of kind is complete, or at once when none is going on.
    const f32 LeftSec = (1.0f - Weather.ChangeFraction) * Wanted.ChangeSec;
    const f32 ShareOfLeft = LeftSec > 0.0f ? DeltaSec / (LeftSec + DeltaSec) : 1.0f;
    const auto Change = [&](f32& Value, const std::optional<f32>& Set, f32 Target, f32 RatePerSec) {
        Value = Set.has_value() ? glm::mix(Value, *Set, ShareOfLeft) : MoveToward(Value, Target, DeltaSec * RatePerSec);
    };
    Change(
        Weather.GroundWetnessRatio,
        Wanted.GroundWetnessRatio,
        GetsWet ? 1.0f : 0.0f,
        1.0f / (GetsWet ? Tuning.GroundWetSec : Tuning.GroundDrySec)
    );
    Change(
        Weather.PuddleFillRatio,
        Wanted.PuddleFillRatio,
        Rains ? 1.0f : 0.0f,
        1.0f / (Rains ? Tuning.PuddleFillSec : Tuning.PuddleDrySec)
    );
    Change(
        Weather.SnowCoverRatio,
        Wanted.SnowCoverRatio,
        LastingSnowCover(Weather.Now),
        Snows ? 1.0f / Tuning.SnowCoverSec : MeltingRate
    );
}

void ChangeLightning(const UpdateWorld& World, world::EntityId Entity, WeatherRuntimeComponent& Weather, f32 DeltaSec) {
    Weather.LightningAgeSec = std::min(Weather.LightningAgeSec + DeltaSec, 1.0e6f);
    core::RandomStream Random = World.MakeTickRandom(World.GetUuid(Entity));
    if (Random.NextFloat01() >= Weather.Now.LightningsPerSec * DeltaSec) {
        return;
    }
    Weather.LightningAgeSec = 0.0f;
    Weather.LightningBearingRad = Random.NextFloatInRange(0.0f, 2.0f * std::numbers::pi_v<f32>);
    Weather.LightningDistanceM = Random.NextFloatInRange(NearestLightningM, FarthestLightningM);
    Weather.LightningSeed = static_cast<u32>(Random.NextU64() >> 40U);
}

void UpdateWeather(UpdateWorld& World) {
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    const WeatherTuningParams& Tuning = World.GetResource<WeatherTuningParams>();
    const world::EntityId Sky = World.Find<world::EnvironmentComponent>();
    const world::EnvironmentComponent Environment =
        Sky.IsValid() ? World.Get<world::EnvironmentComponent>(Sky) : world::EnvironmentComponent{};
    const core::Vec3 WindDirection = Environment.GetWindDirection();
    World.Each<WeatherComponent, WeatherRuntimeComponent>(
        [&](world::EntityId Entity, const WeatherComponent& Wanted, WeatherRuntimeComponent& Weather) {
            const WeatherConditions Target = ApplySetValues(Tuning.Of(Wanted.Kind), Wanted);
            if (!Weather.Started || (Weather.Following != Wanted && Time.IsPausedByTools())) {
                Settle(Weather, Wanted, Target);
                Weather.Started = true;
            } else if (Weather.Following.Kind != Wanted.Kind) {
                Weather.ChangedFrom = Weather.Now;
                Weather.ChangeFraction = 0.0f;
            }
            Weather.Following = Wanted;
            const f32 DeltaSec = Time.DeltaSec;
            Weather.ChangeFraction =
                Wanted.ChangeSec > 0.0f ? std::min(Weather.ChangeFraction + (DeltaSec / Wanted.ChangeSec), 1.0f) : 1.0f;
            Weather.Now = Blend(Weather.ChangedFrom, Target, glm::smoothstep(0.0f, 1.0f, Weather.ChangeFraction));

            Weather.AgeSec += DeltaSec;
            ChangeStrength(Weather, std::clamp(Environment.WindGustStrength, 0.0f, 1.0f));
            Weather.WindVelocityMps = WindDirection * (Weather.Now.WindSpeedMps * Weather.GustScale);
            Weather.RainVelocityMps = Weather.WindVelocityMps - (core::Axis::Up * RainFallSpeedMps);
            Weather.SnowVelocityMps = Weather.WindVelocityMps - (core::Axis::Up * SnowFallSpeedMps);
            if (DeltaSec > 0.0f) {
                Travel(Weather.RainTravelM, Weather.RainVelocityMps, DeltaSec);
                Travel(Weather.SnowTravelM, Weather.SnowVelocityMps, DeltaSec);
                Travel(Weather.AirTravelM, Weather.WindVelocityMps, DeltaSec);
                ChangeGround(Weather, Tuning, DeltaSec);
                ChangeLightning(World, Entity, Weather, DeltaSec);
            }
        }
    );
}

}  // namespace

void RegisterWeatherTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<WeatherComponent>();
    TargetWorld.RegisterComponent<WeatherRuntimeComponent>();
    TargetWorld.RegisterGameTuning<WeatherTuningParams>();
}

core::Result<void> AddWeatherSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "weather.update",
             .Stage = world::SystemStage::Gameplay,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &UpdateWeather,
            WeatherWrite
        )
    );
}

}  // namespace plana::weather
