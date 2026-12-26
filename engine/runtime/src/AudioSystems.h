#pragma once

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/audio/SoundCue.h"
#include "plana/audio/SpatialMix.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"
#include "plana/world/Sound.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorldFwd.h"
#include "plana/world/Time.h"

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::runtime {

struct RuntimeWriteKey;

// How much a sound matters when more want to play than the limits allow.
struct SoundRank {
    audio::SoundPriority Priority = audio::SoundPriority::Normal;
    f32 Loudness = 1.0f;
};

struct SoundVoice {
    audio::AudioStreamHandle Stream{};
    core::SoundCuePath Cue;
    SoundRank Rank{};
    bool Looping = false;
    world::EntityRef Emitter{};
    bool Spatial = true;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    f32 VolumeGain = 1.0f;
    // VolumeGain without the random part, so that equal plays of a cue rank equal.
    f32 RankGain = 1.0f;
    audio::SpatialAttenuation Attenuation{};
    f32 OccludedGain = 1.0f;
    f32 OccludedLowPassHz = 1000.0f;
    // Empty until the first check: a new sound starts as muffled as its place is, and only changes are gradual.
    std::optional<f32> Occlusion;
};

struct SoundStart {
    world::SoundPlayRequest Request;
    bool Looping = false;
    std::shared_ptr<const audio::SoundCueDescription> Cue;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    SoundRank Rank{};
};

// Numbers the random draws of a play: which sound of a cue, its pitch, how long an ambient sound waits.
struct SoundRandomState {
    static constexpr std::string_view ResourceName = "SoundRandomState";
    using WriteKey = RuntimeWriteKey;

    u32 DrawCount = 0;
};

class SoundPlayer;

using PlaySoundsWorld = world::SystemWorld<
    world::Reads<
        world::ActiveCamera,
        world::GlobalTransformComponent,
        world::FixedTime,
        world::ReverbZoneComponent,
        world::AmbientSoundComponent,
        physics::PhysicsWorld,
        asset::AssetManager>,
    world::Writes<SoundPlayer, audio::AudioEngine, SoundRandomState, world::AmbientSoundRuntimeComponent>,
    world::Sends<>,
    world::Takes<world::SoundPlayRequest>>;

class SoundPlayer {
public:
    static constexpr std::string_view ServiceName = "SoundPlayer";
    static constexpr bool OutsideSimulation = true;

    explicit SoundPlayer(const platform::VirtualFileSystem& InVfs) noexcept
        : Vfs(InVfs) {}

    void Step(PlaySoundsWorld& World);
    void Release(audio::AudioEngine& Audio);
    void ReleaseScene(audio::AudioEngine& Audio);

    [[nodiscard]] audio::SoundCueLibrary& GetCues() noexcept {
        return Cues;
    }
    [[nodiscard]] core::Json Inspect() const;

private:
    [[nodiscard]] const std::vector<u8>& GetOrLoadFile(const asset::AssetManager& Assets, const core::SoundPath& Sound);
    // Sounds in the world stop with it while the game is paused; 2D ones (UI, music) play on.
    void SetWorldSoundsPaused(audio::AudioEngine& Audio, bool Held);
    void CloseEndedVoices(audio::AudioEngine& Audio);
    void AddStart(
        PlaySoundsWorld& World,
        const world::SoundPlayRequest& Request,
        bool Looping,
        const world::GlobalTransformComponent* Listener,
        std::vector<SoundStart>& Starts
    );
    [[nodiscard]] bool MakeRoomFor(const SoundStart& Start, audio::AudioEngine& Audio);
    void StartSound(PlaySoundsWorld& World, const SoundStart& Start);
    void StartLoudestFirst(PlaySoundsWorld& World, std::vector<SoundStart> Starts);
    void StopUnheardLoops(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener);
    void UpdateAmbientSounds(
        PlaySoundsWorld& World,
        const world::GlobalTransformComponent* Listener,
        f32 DeltaSec,
        std::vector<SoundStart>& Starts
    );
    void UpdateReverb(audio::AudioEngine& Audio, const world::ReverbZoneComponent* Zone, f32 DeltaSec);
    void UpdateVoices(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener, f32 DeltaSec);
    void ReleaseVoices(audio::AudioEngine& Audio, bool Keep2D);

    static constexpr f32 DryReverbDecaySec = 1.0f;
    // All cues together; each cue has its own max_voices below this.
    static constexpr usize MaxVoices = 64;

    audio::SoundCueLibrary Cues;
    bool WorldSoundsPaused = false;
    f32 ReverbDecaySec = DryReverbDecaySec;
    f32 ReverbWetGain = 0.0f;
    u64 LimitedCount = 0;
    std::vector<SoundVoice> Voices;
    std::map<std::string, std::vector<u8>, std::less<>> Files;
    const platform::VirtualFileSystem& Vfs;
};

void RegisterSoundTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddAudioSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    audio::AudioEngine& Audio,
    SoundPlayer& Sounds
);

}  // namespace plana::runtime
