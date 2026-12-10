#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::audio {
class AudioEngine;
}  // namespace plana::audio

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

// The audio systems and service (AGENTS.md rule `scheduled-systems`). They live in the runtime because plana::audio
// does not know the World (its AudioClock is a world resource); the runtime's stage table orders them.
//   audio.update (Input): mixes the tick's frames and advances the AudioClock before anything reads the time.
// Puts Audio in TargetWorld as an engine service; Audio must outlive TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddAudioSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    audio::AudioEngine& Audio
);

}  // namespace plana::runtime
