#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Result.h"
#include "plana/runtime/SequenceFormat.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorldFwd.h"

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

struct RuntimeConfig;
struct SequenceInfo;

struct SequenceTrackCache {
    asset::AnimationLease Clip;
    audio::AudioStreamHandle Stream{};
    bool AudioFailed = false;
    bool StreamPlaying = false;
};

struct SequencePlayerCache {
    core::SequencePath Path;
    std::shared_ptr<const SequenceDescription> Loaded;
    std::vector<SequenceTrackCache> Tracks;
    world::EntityId ViewCamera{};
    bool ViewCameraWasActive = false;
};

class SequenceService;

using SequenceWorld = world::SystemWorld<
    world::Reads<
        world::AudioClock,
        world::SequencePlayerComponent,
        world::GlobalTransformComponent,
        world::DirectionalLightComponent>,
    world::Writes<
        world::SequencePlayerRuntimeComponent,
        world::DirectionalLightRuntimeComponent,
        world::TransformComponent,
        world::CameraComponent,
        world::ProjectionComponent,
        world::SequenceFinishedMessage,
        SequenceService,
        audio::AudioEngine,
        asset::AssetManager>,
    world::Sends<anim::AnimationExternalDriveRequest>,
    world::Takes<world::SequencePlayRequest>>;

class SequenceService {
public:
    static constexpr std::string_view ServiceName = "SequenceService";

    SequenceService(const platform::VirtualFileSystem& InVfs, const RuntimeConfig& InConfig) noexcept
        : Vfs(InVfs)
        , Config(InConfig) {}

    void Step(SequenceWorld& World);
    void Release(audio::AudioEngine& Audio);

    [[nodiscard]] bool LoadsAssetsSync() const noexcept;
    [[nodiscard]] const platform::VirtualFileSystem& GetVfs() const noexcept {
        return Vfs;
    }

    [[nodiscard]] SequenceLibrary& GetSequences() noexcept {
        return Sequences;
    }

    // Whether a player shows its camera, which it gives back when the sequence ends.
    [[nodiscard]] bool HoldsViewCamera() const noexcept;
    [[nodiscard]] std::optional<SequenceInfo> Describe(
        world::EntityId Player,
        const asset::AssetManager& Assets,
        const audio::AudioEngine& Audio
    ) const;
    [[nodiscard]] bool LocksPlayerInput(const world::World& SourceWorld) const;

private:
    SequenceLibrary Sequences;
    std::map<world::EntityId, SequencePlayerCache> Players;
    const platform::VirtualFileSystem& Vfs;
    const RuntimeConfig& Config;
};

[[nodiscard]] core::Result<void> AddSequenceSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    SequenceService& Sequences
);

}  // namespace plana::runtime
