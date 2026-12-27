#pragma once

#include <array>
#include <string_view>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorldFwd.h"

namespace plana::asset {
class AssetManager;
}  // namespace plana::asset

namespace plana::physics {
class PhysicsWorld;
}  // namespace plana::physics

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::weather {
struct WeatherRuntimeComponent;
}  // namespace plana::weather

namespace plana::world {
struct ActiveCamera;
struct FixedTime;
struct GlobalTransformComponent;
class World;
}  // namespace plana::world

namespace plana::runtime {

class WeatherSounds;

using WeatherSoundsWorld = world::SystemWorld<
    world::Reads<
        weather::WeatherRuntimeComponent,
        world::ActiveCamera,
        world::GlobalTransformComponent,
        world::FixedTime,
        physics::PhysicsWorld,
        asset::AssetManager>,
    world::Writes<WeatherSounds, audio::AudioEngine>>;

// Rain, wind and thunder of the scene's weather, muffled where the listener stands under a roof.
class WeatherSounds {
public:
    static constexpr std::string_view ServiceName = "WeatherSounds";
    static constexpr bool OutsideSimulation = true;

    explicit WeatherSounds(const platform::VirtualFileSystem& InVfs) noexcept
        : Vfs(InVfs) {}

    void Step(WeatherSoundsWorld& World);
    void Release(audio::AudioEngine& Audio);
    [[nodiscard]] core::Json Inspect() const;

private:
    enum Loop : u8 {
        Rain,
        Downpour,
        Wind,
        LoopCount,
    };
    struct Thunder {
        f32 WaitSec = 0.0f;
        f32 DistanceM = 0.0f;
        f32 BearingRadians = 0.0f;
        audio::AudioStreamHandle Stream{};
    };

    void Hold(audio::AudioEngine& Audio, bool Paused);
    void UpdateLoop(audio::AudioEngine& Audio, const asset::AssetManager& Assets, Loop Index, f32 Gain);
    void UpdateThunder(audio::AudioEngine& Audio, const asset::AssetManager& Assets, Thunder& Clap, f32 DeltaSec);

    const platform::VirtualFileSystem& Vfs;
    std::array<audio::AudioStreamHandle, LoopCount> Loops{};
    std::array<f32, LoopCount> LoopGains{};
    std::vector<Thunder> Thunders;
    core::Quat ListenerRotation{1.0f, 0.0f, 0.0f, 0.0f};
    // Share of the sky that is open above the listener.
    f32 Openness = 1.0f;
    bool Held = false;
};

[[nodiscard]] core::Result<void> AddWeatherSounds(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    WeatherSounds& Sounds
);

}  // namespace plana::runtime
