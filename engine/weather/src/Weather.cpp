#include "plana/weather/Weather.h"

#include <algorithm>
#include <numbers>

#include "WeatherWriteKey.h"
#include "plana/weather/WeatherComponents.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::weather {

namespace {

using UpdateWorld = world::SystemWorld<
    world::Reads<WeatherComponent, WeatherTuningParams, world::FixedTime>,
    world::Writes<WeatherRuntimeComponent>>;

constexpr f32 PeriodM = WeatherRuntimeComponent::TravelPeriodM;
constexpr f32 CloudPeriodM = WeatherRuntimeComponent::CloudTravelPeriodM;
// The air is never still at the height of the clouds.
constexpr f32 CalmCloudSpeedMps = 10.0f;
constexpr f32 RainFallSpeedMps = 8.0f;
constexpr f32 SnowFallSpeedMps = 1.2f;
constexpr f32 SettledPuddleFill = 0.8f;
constexpr f32 NearestLightningM = 700.0f;
constexpr f32 FarthestLightningM = 3500.0f;

[[nodiscard]] f32 MoveToward(f32 Value, f32 Target, f32 Step) {
    return Value < Target ? std::min(Value + Step, Target) : std::max(Value - Step, Target);
}

// Wraps to half of WrapM on both sides of 0, so that a start at 0 does not wrap in its first tick.
[[nodiscard]] f32 WrapTravel(f32 Value, f32 WrapM) {
    return Value - (WrapM * std::floor((Value / WrapM) + 0.5f));
}

void Travel(core::Vec3& TravelM, const core::Vec3& VelocityMps, f32 WrapM, f32 DeltaSec) {
    TravelM += VelocityMps * DeltaSec;
    TravelM = {WrapTravel(TravelM.x, WrapM), WrapTravel(TravelM.y, WrapM), WrapTravel(TravelM.z, WrapM)};
}

// The state long after a weather began: how a scene starts, and what the paused Editor shows.
void Settle(WeatherRuntimeComponent& Weather, const WeatherConditions& Conditions) {
    Weather.Now = Conditions;
    Weather.ChangedFrom = Conditions;
    const bool Rains = Conditions.RainPerHourMm > 0.0f;
    Weather.GroundWetnessRatio = Rains ? 1.0f : 0.0f;
    Weather.PuddleFillRatio = Rains ? SettledPuddleFill : 0.0f;
    Weather.SnowCoverRatio = Conditions.SnowPerHourMm > 0.0f ? 1.0f : 0.0f;
}

void ChangeGround(WeatherRuntimeComponent& Weather, const WeatherTuningParams& Tuning, f32 DeltaSec) {
    const bool Rains = Weather.Now.RainPerHourMm > 0.1f;
    const bool Snows = Weather.Now.SnowPerHourMm > 0.1f;
    const f32 MeltingRate = (Rains ? 2.0f : 1.0f) / Tuning.SnowMeltSec;
    const bool Melts = !Snows && Weather.SnowCoverRatio > 0.0f;
    const bool GetsWet = Rains || Melts;
    Weather.GroundWetnessRatio = MoveToward(
        Weather.GroundWetnessRatio,
        GetsWet ? 1.0f : 0.0f,
        DeltaSec / (GetsWet ? Tuning.GroundWetSec : Tuning.GroundDrySec)
    );
    Weather.PuddleFillRatio = MoveToward(
        Weather.PuddleFillRatio,
        Rains ? 1.0f : 0.0f,
        DeltaSec / (Rains ? Tuning.PuddleFillSec : Tuning.PuddleDrySec)
    );
    Weather.SnowCoverRatio = MoveToward(
        Weather.SnowCoverRatio,
        Snows ? 1.0f : 0.0f,
        DeltaSec * (Snows ? 1.0f / Tuning.SnowCoverSec : MeltingRate)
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
    World.Each<WeatherComponent, WeatherRuntimeComponent>(
        [&](world::EntityId Entity, const WeatherComponent& Wanted, WeatherRuntimeComponent& Weather) {
            const WeatherConditions& Target = Tuning.Of(Wanted.Kind);
            const bool KindChanged = Weather.ChangingTo != Wanted.Kind;
            if (!Weather.Started || (KindChanged && Time.IsPausedByTools())) {
                Settle(Weather, Target);
                Weather.Started = true;
                Weather.ChangingTo = Wanted.Kind;
                Weather.ChangeElapsedSec = Wanted.ChangeSec;
            } else if (KindChanged) {
                Weather.ChangedFrom = Weather.Now;
                Weather.ChangingTo = Wanted.Kind;
                Weather.ChangeElapsedSec = 0.0f;
            }
            const f32 DeltaSec = Time.DeltaSec;
            Weather.ChangeElapsedSec = std::min(Weather.ChangeElapsedSec + DeltaSec, Wanted.ChangeSec);
            const f32 Share = Wanted.ChangeSec > 0.0f ? Weather.ChangeElapsedSec / Wanted.ChangeSec : 1.0f;
            Weather.Now = Blend(Weather.ChangedFrom, Target, glm::smoothstep(0.0f, 1.0f, Share));

            Weather.WindVelocityMps = core::Axis::Forward * Weather.Now.WindSpeedMps;
            Weather.RainVelocityMps = Weather.WindVelocityMps - (core::Axis::Up * RainFallSpeedMps);
            Weather.SnowVelocityMps = Weather.WindVelocityMps - (core::Axis::Up * SnowFallSpeedMps);
            Weather.CloudVelocityMps = Weather.WindVelocityMps + (core::Axis::Forward * CalmCloudSpeedMps);
            if (DeltaSec > 0.0f) {
                Travel(Weather.RainTravelM, Weather.RainVelocityMps, PeriodM, DeltaSec);
                Travel(Weather.SnowTravelM, Weather.SnowVelocityMps, PeriodM, DeltaSec);
                Travel(Weather.AirTravelM, Weather.WindVelocityMps, PeriodM, DeltaSec);
                Travel(Weather.CloudTravelM, Weather.CloudVelocityMps, CloudPeriodM, DeltaSec);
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
