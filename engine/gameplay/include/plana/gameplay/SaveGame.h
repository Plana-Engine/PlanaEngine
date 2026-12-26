#pragma once

#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/PersonId.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/SchemaUpgrade.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/GameResource.h"
#include "plana/world/SystemSchedulerFwd.h"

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

struct DeleteSaveRequest {
    core::StringId Slot;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class SaveSlotOperation : u8 {
    Save,
    Load,
    Delete,
};

// The answer to a SaveGameRequest, LoadGameRequest or DeleteSaveRequest, readable on the next tick. After a load that
// is the loaded scene's first tick, so an OnEnter system can tell a loaded game from a new one.
struct SaveSlotResultMessage {
    using IsMessage = std::true_type;

    core::StringId Slot;
    SaveSlotOperation Operation = SaveSlotOperation::Save;
    std::string Error;  // empty when it worked

    [[nodiscard]] bool Succeeded() const noexcept {
        return Error.empty();
    }
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SaveSlotItem {
    core::StringId Slot;
    i64 WrittenUnixSec = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The save files the player has, in order of their names; the engine keeps it up to date.
struct SaveSlotsResource {
    static constexpr std::string_view ResourceName = "SaveSlots";

    std::vector<SaveSlotItem> Slots;

    [[nodiscard]] const SaveSlotItem* Find(core::StringId Slot) const;
};

// How the runtime, which alone touches the save files, hands what it found to the simulation. A request, so a replay
// repeats the recorded answer instead of reading or writing the player's files.
struct SaveSlotsUpdateRequest {
    std::vector<SaveSlotItem> Slots;
    core::StringId AnsweredSlot;  // empty when only the list changed
    SaveSlotOperation Operation = SaveSlotOperation::Save;
    std::string Error;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SavedComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] std::span<const core::SchemaUpgradeStep> GetSaveUpgradeSteps() noexcept;
[[nodiscard]] i32 GetSaveSchemaVersion() noexcept;

[[nodiscard]] core::Result<std::string> GetSaveSlotPath(core::StringId Slot);
inline constexpr std::string_view SaveSlotFileSuffix = ".save.json";
// Empty for a file that is no save slot.
[[nodiscard]] core::StringId FindSlotOfSaveFile(std::string_view Path);

enum class SaveScope : u8 {
    Game,
    FastRestart,
};

struct FastRestartRun {
    u64 Tick = 0;
    u64 RandomSeed = 0;
    bool Paused = false;
    bool Played = false;
    std::string NewSceneName;  // of a scene that has no file yet
    core::Json SceneEdits;
    std::string PlayStartScene;
    u64 PlayStartTick = 0;
    core::Json PlayStartSceneEdits;
    core::Json UnsavedTuning;  // changed fields by domain
    core::Json UnsavedParticleEffects;  // file path -> the effect as edited
    core::Json MaterialOverrides;  // material path -> its fields as edited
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
    core::StringId GamePause;  // only a Fast Restart comes back paused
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
        std::optional<core::PersonId> Person;  // files of older versions name only the slot
        std::optional<u32> Slot;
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

[[nodiscard]] core::Result<void> AddSaveGameSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
