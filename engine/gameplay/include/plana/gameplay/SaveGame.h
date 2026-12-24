#pragma once

#include <span>
#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/SchemaUpgrade.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/GameResource.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

struct SaveGameRequest {
    core::StringId Slot;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LoadGameRequest {
    core::StringId Slot;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SavedComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] std::span<const core::SchemaUpgradeStep> GetSaveUpgradeSteps() noexcept;
[[nodiscard]] i32 GetSaveSchemaVersion() noexcept;

[[nodiscard]] core::Result<std::string> GetSaveSlotPath(core::StringId Slot);

enum class SaveScope : u8 {
    Game,
    FastRestart,
};

struct FastRestartRun {
    u64 Tick = 0;
    u64 AudioClockFrames = 0;
    bool Paused = false;
    bool Played = false;
    core::Json SceneEdits;
    std::string PlayStartScene;
    u64 PlayStartTick = 0;
    core::Json PlayStartSceneEdits;
    core::Json UnsavedTuning;  // changed fields by domain
    core::Json UnsavedParticleEffects;  // file path -> the effect as edited
};

[[nodiscard]] core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene);
[[nodiscard]] core::Result<core::Json> SaveGameToJson(
    const world::World& Source,
    std::string_view Scene,
    const FastRestartRun& Run
);

struct SaveGameContents {
    SaveScope Scope = SaveScope::Game;
    core::ScenePath Scene;
    core::StringId GameState;
    std::vector<world::GameResourceSetter> GameResources;

    struct Entity {
        core::Uuid Id;
        std::string Name;
        core::Json Components;
        core::Json EngineState;
        bool SpawnedAtRuntime = false;
    };
    std::vector<Entity> Entities;

    struct Player {
        u32 Slot = 0;
        core::Uuid Controlled;
    };
    std::vector<Player> Players;

    u64 UuidCounter = 0;

    FastRestartRun Run;
    std::vector<std::string> Dropped;
};

[[nodiscard]] core::Result<SaveGameContents> SaveGameFromJson(
    core::Json Root,
    const world::World& Target,
    SaveScope Scope,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
);
[[nodiscard]] core::Result<SaveGameContents> SaveGameFromJson(
    core::Json Root,
    const world::World& Target,
    SaveScope Scope
);

void RegisterSaveGameTypes(world::World& TargetWorld);

}  // namespace plana::gameplay
