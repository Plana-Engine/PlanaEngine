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

// A timeline entity's loaded clips and open music stream. A cache: dropping it only reloads the assets and reopens the
// stream at the timeline's current time.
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

// runtime.timeline's caches, as an engine service (plana/world/EngineService.h): the clips and music stream of each
// timeline entity, pruned every tick to the timelines still in the world.
class TimelinePlayer {
public:
    static constexpr std::string_view ServiceName = "TimelinePlayer";

    TimelinePlayer(const platform::VirtualFileSystem& InVfs, const RuntimeConfig& InConfig) noexcept
        : Vfs(InVfs)
        , Config(InConfig) {}

    // Closes every music stream and drops the clips (scene change, shutdown).
    void Release(audio::AudioEngine& Audio);

    // Clips load synchronously (headless deterministic runs).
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

// runtime.timeline (Input, right after audio.update): drives every TimelineComponent's performer, camera and light from
// the audio clock (RuntimeTimeline.cpp). Puts Timelines in TargetWorld as an engine service; Timelines must outlive
// TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddTimelineSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    TimelinePlayer& Timelines
);

}  // namespace plana::runtime
