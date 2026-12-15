#pragma once

#include <map>
#include <memory>
#include <string_view>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Result.h"
#include "plana/runtime/SequenceFormat.h"
#include "plana/world/Entity.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

struct RuntimeConfig;

struct SequenceTrackCache {
    asset::AnimationLease Clip;
    audio::AudioStreamHandle Stream{};
    bool AudioFailed = false;
    bool StreamPlaying = false;
};

// What runtime.sequences keeps per player entity: the loaded file, each track's clip and music stream, and the camera
// it took as the view (to put its IsActive back).
struct SequencePlayerCache {
    core::SequencePath Path;
    std::shared_ptr<const SequenceDescription> Loaded;
    std::vector<SequenceTrackCache> Tracks;
    world::EntityId ViewCamera{};
    bool ViewCameraWasActive = false;
};

class SequenceService {
public:
    static constexpr std::string_view ServiceName = "SequenceService";

    SequenceService(const platform::VirtualFileSystem& InVfs, const RuntimeConfig& InConfig) noexcept
        : Vfs(InVfs)
        , Config(InConfig) {}

    void Release(audio::AudioEngine& Audio);

    [[nodiscard]] bool LoadsAssetsSync() const noexcept;
    [[nodiscard]] const platform::VirtualFileSystem& GetVfs() const noexcept {
        return Vfs;
    }

    [[nodiscard]] SequenceLibrary& GetSequences() noexcept {
        return Sequences;
    }

    [[nodiscard]] std::map<world::EntityId, SequencePlayerCache>& GetPlayers() noexcept {
        return Players;
    }

private:
    SequenceLibrary Sequences;
    std::map<world::EntityId, SequencePlayerCache> Players;
    const platform::VirtualFileSystem& Vfs;
    const RuntimeConfig& Config;
};

// True while a running sequence (plana/world/SequencePlayer.h) asks for lock_player_input.
[[nodiscard]] bool SequenceLocksPlayerInput(const world::World& SourceWorld, SequenceService& Sequences);

[[nodiscard]] core::Result<void> AddSequenceSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    SequenceService& Sequences
);

}  // namespace plana::runtime
