#include "WeatherSounds.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "SoundFile.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/weather/WeatherComponents.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr f32 SpeedOfSoundMps = 343.0f;
constexpr f32 NearThunderM = 1600.0f;
constexpr f32 ShelterChangeSec = 0.5f;
constexpr f32 ShelteredGain = 0.3f;
constexpr f32 ShelteredLowPassHz = 900.0f;
constexpr f32 OpenLowPassHz = 20000.0f;
constexpr f32 SilentGain = 0.001f;

[[nodiscard]] f32 MeasureOpenness(const physics::PhysicsWorld& Physics, const core::WorldPosition64& Listener) {
    constexpr u32 SideCount = 8;
    constexpr f32 SideSlope = 0.8f;
    constexpr f64 HighestRoofM = 60.0;
    const auto IsOpen = [&](const core::Vec3& Direction) {
        return !Physics
                    .RaycastClosest(
                        {.Origin = Listener,
                         .Direction = glm::normalize(Direction),
                         .MaxDistance = HighestRoofM,
                         .Filter = {.LayerMask = Physics.LayerBit(physics::DefaultPhysicsLayer)}}
                    )
                    .Hit;
    };
    // What is right above counts as much as all around.
    f32 Open = IsOpen(core::Axis::Up) ? 0.5f : 0.0f;
    for (u32 Side = 0; Side < SideCount; ++Side) {
        const f32 Turn = 2.0f * std::numbers::pi_v<f32> * static_cast<f32>(Side) / static_cast<f32>(SideCount);
        if (IsOpen({std::cos(Turn), SideSlope, std::sin(Turn)})) {
            Open += 0.5f / static_cast<f32>(SideCount);
        }
    }
    return Open;
}

[[nodiscard]] f32 LowPassHzAt(f32 Openness) {
    return ShelteredLowPassHz * std::pow(OpenLowPassHz / ShelteredLowPassHz, Openness);
}

[[nodiscard]] audio::AudioStreamHandle OpenSound(
    audio::AudioEngine& Audio,
    const platform::VirtualFileSystem& Vfs,
    const asset::AssetManager& Assets,
    const core::SoundPath& Sound,
    bool Looping
) {
    core::Result<std::vector<u8>> Bytes = ReadSoundFile(Vfs, Assets, Sound);
    if (!Bytes) {
        PLANA_LOG_WARN("Weather sound did not load: {}", Bytes.error().Message);
        return {};
    }
    const core::Result<audio::AudioStreamHandle> Opened =
        Audio.OpenStreamFromMemory(*std::move(Bytes), audio::SoundCategory::Ambience, Sound.GetPath());
    if (!Opened) {
        PLANA_LOG_WARN("Weather sound '{}' failed to open: {}", Sound.GetPath(), Opened.error().Message);
        return {};
    }
    Audio.SetStreamLooping(*Opened, Looping);
    return *Opened;
}

void PlayWeatherSounds(WeatherSoundsWorld& World) {
    World.GetResource<WeatherSounds>().Step(World);
}

}  // namespace

void WeatherSounds::Step(WeatherSoundsWorld& World) {
    audio::AudioEngine& Audio = World.GetResource<audio::AudioEngine>();
    const world::EntityId Entity = World.Find<weather::WeatherRuntimeComponent>();
    if (!Audio.IsInitialized() || !Entity.IsValid()) {
        Release(Audio);
        return;
    }
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    Hold(Audio, Time.IsPausedByGame());
    const auto& Weather = World.Get<weather::WeatherRuntimeComponent>(Entity);
    const f32 RainPerHourMm = Weather.Now.RainPerHourMm * Weather.SpellScale;
    const f32 WindSpeedMps = Weather.Now.WindSpeedMps * Weather.GustScale;
    const asset::AssetManager& Assets = World.GetResource<asset::AssetManager>();

    const world::EntityId Camera = world::ActiveCameraOf(World);
    const auto* const Listener = Camera.IsValid() ? World.TryGet<world::GlobalTransformComponent>(Camera) : nullptr;
    const physics::PhysicsWorld* const Physics = World.TryGetResource<physics::PhysicsWorld>();
    const bool IsHeard = RainPerHourMm > 0.0f || WindSpeedMps > 0.0f || !Thunders.empty();
    if (Listener != nullptr) {
        ListenerRotation = Listener->Rotation;
        if (Physics != nullptr && IsHeard) {
            const f32 Step = Time.DeltaSec / ShelterChangeSec;
            Openness += std::clamp(MeasureOpenness(*Physics, Listener->Position) - Openness, -Step, Step);
        }
    }

    constexpr f32 FullRainMmPerHour = 6.0f;
    constexpr f32 FullDownpourMmPerHour = 40.0f;
    constexpr f32 FullWindMps = 11.0f;
    const f32 Pouring = glm::smoothstep(FullRainMmPerHour, FullDownpourMmPerHour, RainPerHourMm);
    UpdateLoop(
        Audio,
        Assets,
        Rain,
        std::sqrt(std::min(RainPerHourMm / FullRainMmPerHour, 1.0f)) * (1.0f - (0.5f * Pouring))
    );
    UpdateLoop(Audio, Assets, Downpour, std::sqrt(Pouring));
    UpdateLoop(Audio, Assets, Wind, std::min(WindSpeedMps / FullWindMps, 1.2f));

    if (Time.DeltaSec > 0.0f && Weather.LightningAgeSec == 0.0f) {
        Thunders.push_back({
            .WaitSec = Weather.LightningDistanceM / SpeedOfSoundMps,
            .DistanceM = Weather.LightningDistanceM,
            .BearingRadians = Weather.LightningBearingRad,
        });
    }
    for (Thunder& Clap : Thunders) {
        UpdateThunder(Audio, Assets, Clap, Time.DeltaSec);
    }
    std::erase_if(Thunders, [&](const Thunder& Clap) {
        if (Clap.WaitSec > 0.0f || (Clap.Stream.IsValid() && !Audio.IsAtEnd(Clap.Stream))) {
            return false;
        }
        if (Clap.Stream.IsValid()) {
            Audio.CloseStream(Clap.Stream);
        }
        return true;
    });
}

void WeatherSounds::Hold(audio::AudioEngine& Audio, bool Paused) {
    if (std::exchange(Held, Paused) == Paused) {
        return;
    }
    const auto HoldStream = [&](audio::AudioStreamHandle Stream) {
        if (Stream.IsValid()) {
            Paused ? Audio.Pause(Stream) : Audio.Play(Stream);
        }
    };
    std::ranges::for_each(Loops, HoldStream);
    std::ranges::for_each(Thunders, HoldStream, &Thunder::Stream);
}

void WeatherSounds::UpdateLoop(audio::AudioEngine& Audio, const asset::AssetManager& Assets, Loop Index, f32 Gain) {
    audio::AudioStreamHandle& Stream = Loops[Index];
    LoopGains[Index] = Gain;
    if (Gain < SilentGain) {
        if (Stream.IsValid()) {
            Audio.CloseStream(std::exchange(Stream, {}));
        }
        return;
    }
    if (!Stream.IsValid()) {
        static const std::array<core::SoundPath, LoopCount> Files{
            core::SoundPath("engine://audio/weather/rain.wav"),
            core::SoundPath("engine://audio/weather/downpour.wav"),
            core::SoundPath("engine://audio/weather/wind.wav"),
        };
        Stream = OpenSound(Audio, Vfs, Assets, Files[Index], true);
        if (!Stream.IsValid()) {
            return;
        }
        if (!Held) {
            Audio.Play(Stream);
        }
    }
    Audio.SetStreamLowPass(Stream, LowPassHzAt(Openness));
    Audio.SetStreamMix(Stream, {.Gain = Gain * glm::mix(ShelteredGain, 1.0f, Openness)});
}

void WeatherSounds::UpdateThunder(
    audio::AudioEngine& Audio,
    const asset::AssetManager& Assets,
    Thunder& Clap,
    f32 DeltaSec
) {
    Clap.WaitSec -= DeltaSec;
    if (Clap.WaitSec > 0.0f) {
        return;
    }
    if (!Clap.Stream.IsValid()) {
        static const core::SoundPath Near("engine://audio/weather/thunder_near.wav");
        static const core::SoundPath Far("engine://audio/weather/thunder_far.wav");
        Clap.Stream = OpenSound(Audio, Vfs, Assets, Clap.DistanceM < NearThunderM ? Near : Far, false);
        if (!Clap.Stream.IsValid()) {
            return;
        }
        if (!Held) {
            Audio.Play(Clap.Stream);
        }
    }
    constexpr f32 LoudestM = 600.0f;
    const f32 DistanceGain = std::min(LoudestM / Clap.DistanceM, 1.0f);
    // The air swallows the high notes of a far thunder.
    const f32 AirLowPassHz = OpenLowPassHz * std::exp(-Clap.DistanceM / 1200.0f);
    const core::Vec3 Toward = glm::angleAxis(Clap.BearingRadians, core::Axis::Up) * core::Axis::Forward;
    Audio.SetStreamLowPass(Clap.Stream, std::min(AirLowPassHz, LowPassHzAt(Openness)));
    Audio.SetStreamMix(
        Clap.Stream,
        {.Gain = DistanceGain * glm::mix(ShelteredGain, 1.0f, Openness),
         .Direction = glm::inverse(ListenerRotation) * Toward}
    );
}

void WeatherSounds::Release(audio::AudioEngine& Audio) {
    for (audio::AudioStreamHandle& Stream : Loops) {
        if (Stream.IsValid()) {
            Audio.CloseStream(std::exchange(Stream, {}));
        }
    }
    for (const Thunder& Clap : Thunders) {
        if (Clap.Stream.IsValid()) {
            Audio.CloseStream(Clap.Stream);
        }
    }
    Thunders.clear();
    LoopGains = {};
    Openness = 1.0f;
}

core::Json WeatherSounds::Inspect() const {
    return core::Json{
        {"rain_gain", LoopGains[Rain]},
        {"downpour_gain", LoopGains[Downpour]},
        {"wind_gain", LoopGains[Wind]},
        {"thunders", Thunders.size()},
        {"openness", Openness},
    };
}

core::Result<void> AddWeatherSounds(world::SystemScheduler& Systems, world::World& TargetWorld, WeatherSounds& Sounds) {
    TargetWorld.SetService(Sounds);
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "audio.weather_sounds",
             .Stage = world::SystemStage::Animation,
             .After = {"audio.play_sounds"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &PlayWeatherSounds
        )
    );
}

}  // namespace plana::runtime
