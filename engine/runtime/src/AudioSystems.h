#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/audio/SoundCue.h"
#include "plana/audio/SpatialMix.h"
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

struct SoundVoice {
    audio::AudioStreamHandle Stream{};
    world::EntityRef Emitter{};
    bool Spatial = true;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    f32 VolumeGain = 1.0f;
    audio::SpatialAttenuation Attenuation{};
    f32 OccludedGain = 1.0f;
    f32 OccludedLowPassHz = 1000.0f;
    f32 Occlusion = 0.0f;
};

struct AmbientEmitter {
    audio::AudioStreamHandle Loop{};
    f32 WaitSec = 0.0f;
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
    world::Writes<SoundPlayer, audio::AudioEngine>,
    world::Sends<>,
    world::Takes<world::SoundPlayRequest>>;

class SoundPlayer {
public:
    static constexpr std::string_view ServiceName = "SoundPlayer";

    explicit SoundPlayer(const platform::VirtualFileSystem& InVfs) noexcept
        : Vfs(InVfs) {}

    void Step(PlaySoundsWorld& World);
    void Release(audio::AudioEngine& Audio);
    void ReleaseScene(audio::AudioEngine& Audio);

    [[nodiscard]] audio::SoundCueLibrary& GetCues() noexcept {
        return Cues;
    }
    [[nodiscard]] u32 GetDrawCount() const noexcept {
        return DrawCount;
    }
    void SetDrawCount(u32 Count) noexcept {
        DrawCount = Count;
    }

private:
    [[nodiscard]] u32 NextDraw() noexcept;
    [[nodiscard]] f32 DrawAmbientWait(const world::AmbientSoundComponent& Ambient);
    [[nodiscard]] const std::vector<u8>& GetOrLoadFile(const asset::AssetManager& Assets, const core::SoundPath& Sound);
    // Sounds in the world stop with it while the game is paused; 2D ones (UI, music) play on.
    void HoldWorldSounds(audio::AudioEngine& Audio, bool Held);
    std::optional<audio::AudioStreamHandle> StartSound(
        PlaySoundsWorld& World,
        const world::SoundPlayRequest& Request,
        bool Looping
    );
    [[nodiscard]] bool IsAmbientInRange(
        PlaySoundsWorld& World,
        world::EntityId Entity,
        const world::AmbientSoundComponent& Ambient,
        const world::GlobalTransformComponent* Listener
    );
    void StopAmbientLoop(audio::AudioEngine& Audio, AmbientEmitter& Emitter);
    void UpdateAmbientSounds(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener, f32 DeltaSec);
    void UpdateReverb(audio::AudioEngine& Audio, const world::ReverbZoneComponent* Zone, f32 DeltaSec);
    void UpdateVoices(PlaySoundsWorld& World, const world::GlobalTransformComponent* Listener, f32 DeltaSec);
    void ReleaseVoices(audio::AudioEngine& Audio, bool Keep2D);

    static constexpr f32 DryReverbDecaySec = 1.0f;

    audio::SoundCueLibrary Cues;
    bool WorldSoundsHeld = false;
    u32 DrawCount = 0;
    f32 ReverbDecaySec = DryReverbDecaySec;
    f32 ReverbWetGain = 0.0f;
    std::map<world::EntityId, AmbientEmitter> AmbientEmitters;
    std::vector<SoundVoice> Voices;
    std::map<std::string, std::vector<u8>, std::less<>> Files;
    const platform::VirtualFileSystem& Vfs;
};

[[nodiscard]] core::Result<void> AddAudioSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    audio::AudioEngine& Audio,
    SoundPlayer& Sounds
);

}  // namespace plana::runtime
