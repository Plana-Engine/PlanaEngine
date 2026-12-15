#pragma once

#include <map>
#include <string>
#include <string_view>

#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Result.h"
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

struct TimelineCacheEntry {
    core::AnimationClipPath ClipPath;
    core::AnimationClipPath CameraClipPath;
    core::SoundPath AudioPath;
    asset::AnimationLease Clip;
    asset::AnimationLease CameraClip;
    audio::AudioStreamHandle Stream{};
    bool AudioFailed = false;
    bool StreamPlaying = false;
};

class TimelinePlayer {
public:
    static constexpr std::string_view ServiceName = "TimelinePlayer";

    TimelinePlayer(const platform::VirtualFileSystem& InVfs, const RuntimeConfig& InConfig) noexcept
        : Vfs(InVfs)
        , Config(InConfig) {}

    void Release(audio::AudioEngine& Audio);

    [[nodiscard]] bool LoadsAssetsSync() const noexcept;
    [[nodiscard]] const platform::VirtualFileSystem& GetVfs() const noexcept {
        return Vfs;
    }

    [[nodiscard]] std::map<world::EntityId, TimelineCacheEntry>& GetEntries() noexcept {
        return Entries;
    }

private:
    std::map<world::EntityId, TimelineCacheEntry> Entries;
    const platform::VirtualFileSystem& Vfs;
    const RuntimeConfig& Config;
};

[[nodiscard]] core::Result<void> AddTimelineSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    TimelinePlayer& Timelines
);

}  // namespace plana::runtime
