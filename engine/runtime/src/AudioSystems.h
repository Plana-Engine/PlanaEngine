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
struct ReverbZoneComponent;
class World;
}  // namespace plana::world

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

class SoundPlayer {
public:
    static constexpr std::string_view ServiceName = "SoundPlayer";

    explicit SoundPlayer(const platform::VirtualFileSystem& InVfs) noexcept
        : Vfs(InVfs) {}

    void Release(audio::AudioEngine& Audio);
    void ReleaseScene(audio::AudioEngine& Audio);

    [[nodiscard]] const platform::VirtualFileSystem& GetVfs() const noexcept {
        return Vfs;
    }
    [[nodiscard]] audio::SoundCueLibrary& GetCues() noexcept {
        return Cues;
    }
    [[nodiscard]] u32 NextDraw() noexcept;
    [[nodiscard]] u32 GetDrawCount() const noexcept {
        return DrawCount;
    }
    void SetDrawCount(u32 Count) noexcept {
        DrawCount = Count;
    }
    void UpdateReverb(audio::AudioEngine& Audio, const world::ReverbZoneComponent* Zone, f32 DeltaSec);
    [[nodiscard]] std::map<world::EntityId, AmbientEmitter>& GetAmbientEmitters() noexcept {
        return AmbientEmitters;
    }
    [[nodiscard]] std::vector<SoundVoice>& GetVoices() noexcept {
        return Voices;
    }
    [[nodiscard]] std::map<std::string, std::vector<u8>, std::less<>>& GetFiles() noexcept {
        return Files;
    }

private:
    void ReleaseVoices(audio::AudioEngine& Audio, bool Keep2D);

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

[[nodiscard]] core::Result<void> AddAudioSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    audio::AudioEngine& Audio,
    SoundPlayer& Sounds
);

}  // namespace plana::runtime
