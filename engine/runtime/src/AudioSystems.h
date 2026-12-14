#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/audio/SoundCue.h"
#include "plana/audio/SpatialMix.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

// A one-shot sound that is playing (world::SoundPlayRequest).
struct SoundVoice {
    audio::AudioStreamHandle Stream{};
    world::EntityRef Emitter{};
    // False for a 2D sound (world::SoundPlayRequest::Spatial): centered, not placed, muffled or reverberated.
    bool Spatial = true;
    // Where it plays: the emitter's position, kept once the emitter is gone.
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    f32 VolumeGain = 1.0f;
    audio::SpatialAttenuation Attenuation{};
    // Behind a wall: the cue's gain and low-pass cutoff (audio::SoundCueDescription).
    f32 OccludedGain = 1.0f;
    f32 OccludedLowPassHz = 1000.0f;
    // How far it has gone behind a wall, 0 (in the open) to 1, moving toward where the line of sight says.
    f32 Occlusion = 0.0f;
};

// An entity with a world::AmbientSoundComponent as audio.play_sounds keeps it: its looping voice, or the wait before
// its next play.
struct AmbientEmitter {
    audio::AudioStreamHandle Loop{};
    f32 WaitSec = 0.0f;
};

// The sounds audio.play_sounds started, the cues and sound files it read, and its random draws for cue variations (an
// engine service: output only, nothing the simulation reads back, so losing it only cuts sounds short).
class SoundPlayer {
public:
    static constexpr std::string_view ServiceName = "SoundPlayer";

    explicit SoundPlayer(const platform::VirtualFileSystem& InVfs) noexcept
        : Vfs(InVfs) {}

    // Stops and closes every playing sound, forgets the ambient emitters and the room reverb, and drops the sound files
    // read so far, so a file changed or added since is read again (shutdown).
    void Release(audio::AudioEngine& Audio);
    // Release for a scene change: the same, except that 2D sounds play on to their end (a menu click that loads a
    // scene), as they belong to no place in the scene.
    void ReleaseScene(audio::AudioEngine& Audio);

    [[nodiscard]] const platform::VirtualFileSystem& GetVfs() const noexcept {
        return Vfs;
    }
    [[nodiscard]] audio::SoundCueLibrary& GetCues() noexcept {
        return Cues;
    }
    // The next random draw for ChooseSoundCuePlay: the same sequence on every run.
    [[nodiscard]] u32 NextDraw() noexcept;
    // The room reverb heard now: the decay of the zone the camera is in, and a wet gain that moves toward it.
    [[nodiscard]] f32& GetReverbDecaySec() noexcept {
        return ReverbDecaySec;
    }
    [[nodiscard]] f32& GetReverbWetGain() noexcept {
        return ReverbWetGain;
    }
    // The ambient sound emitters by entity, pruned each tick to the entities that still have the component.
    [[nodiscard]] std::map<world::EntityId, AmbientEmitter>& GetAmbientEmitters() noexcept {
        return AmbientEmitters;
    }
    [[nodiscard]] std::vector<SoundVoice>& GetVoices() noexcept {
        return Voices;
    }
    // Encoded bytes of each sound file read so far, by path ("" when it could not be read, so it is tried once).
    [[nodiscard]] std::map<std::string, std::vector<u8>, std::less<>>& GetFiles() noexcept {
        return Files;
    }

private:
    void ReleaseVoices(audio::AudioEngine& Audio, bool Keep2D);

    // The reverb before the camera is in any zone (heard dry: the wet gain is 0).
    static constexpr f32 DryReverbDecaySec = 1.0f;

    audio::SoundCueLibrary Cues;
    u32 DrawCount = 0;
    f32 ReverbDecaySec = DryReverbDecaySec;
    f32 ReverbWetGain = 0.0f;
    std::map<world::EntityId, AmbientEmitter> AmbientEmitters;
    std::vector<SoundVoice> Voices;
    std::map<std::string, std::vector<u8>, std::less<>> Files;
    const platform::VirtualFileSystem& Vfs;
};

// The audio systems and services (AGENTS.md rule `scheduled-systems`). They live in the runtime because plana::audio
// does not know the World (its AudioClock is a world resource); the runtime's stage table orders them.
//   audio.update (Input): mixes the tick's frames and advances the AudioClock before anything reads the time.
//   audio.footsteps (Animation, after anim.finish): sends a world::SoundPlayRequest for each Footstep notify of an
//   entity with a world::FootstepSoundComponent.
//   audio.play_sounds (Animation, once every emitter transform is final): starts the tick's world::SoundPlayRequest
//   cues and world::AmbientSoundComponent sounds, places every playing sound by where its emitter is from the active
//   camera, muffles the ones behind a wall (a physics ray from the camera), sets the room reverb of the
//   world::ReverbZoneComponent the camera is in, and closes finished ones.
// Puts Audio and Sounds in TargetWorld as engine services; both must outlive TargetWorld's use of them.
[[nodiscard]] core::Result<void> AddAudioSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    audio::AudioEngine& Audio,
    SoundPlayer& Sounds
);

}  // namespace plana::runtime
