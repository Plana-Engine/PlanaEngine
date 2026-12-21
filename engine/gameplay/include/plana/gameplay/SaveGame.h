#pragma once

// Save files: the game decides what a save holds. A save keeps the scene the game is in, its flow state
// (GameStateResource), every game resource it registered (plana/world/GameResource.h: keys found, the checkpoint
// reached) by type name, and every entity it marked with SavedComponent, with its children (a door's state, a chaser's
// position, an item dropped while playing). IGameModule has no save hooks: what a save leaves out comes back as the
// scene file has it. A game system asks for a save or a load with a request; the runtime does it as soon as the tick
// ends:
//   World.SendRequest(gameplay::SaveGameRequest{.Slot = "checkpoint"_id});   // the tick's end state
//   World.SendRequest(gameplay::LoadGameRequest{.Slot = "checkpoint"_id});
// Loading reads and checks the whole file first and leaves the running game as it is when it is broken, missing or
// names something this game no longer has (the error is logged). Otherwise it loads the saved scene (World::Clear
// puts every game resource back to its default) and, before anything else runs, puts the saved values in:
//   - game resources take their saved values;
//   - a saved entity the scene holds takes its saved components (and loses the ones it no longer had); one the scene
//     does not hold is spawned again with its Uuid (spawned at runtime if it was);
//   - a marked scene entity, or a child of one, that the save does not hold is despawned (an item picked up);
//   - a player whose controlled entity is saved comes back steering it, so it does not join again and the game's
//     AddOnPlayerJoined systems do not run for it: mark Saved everything they set up (the character, a camera rig
//     following it). A player whose character is not saved joins as after any scene load.
// The saved state is entered on the next tick, as a SceneLoadRequest with NextState does. A file is
// 'save://<slot>.save.json' (platform::VfsConfig::SaveDirectory); an old file is brought up to date by
// core::UpgradeSchemaVersion before it is read.
//   {"schema_version": 1, "scene": "game://scenes/house.scene.json", "game_state": "Playing",
//    "game_resources": {"CollectedKeys": {"count": 2}},
//    "entities": [{"uuid": "...", "name": "CellarDoor", "components": {"Saved": {}, "Transform": {...}}}],
//    "players": [{"slot": 0, "controlled": "<uuid of a saved entity>"}], "uuid_counter": 12}
//
// A Fast Restart (engine_rebuild_restart) is the same file with a wider scope (SaveScope::FastRestart): every entity,
// every field of every component, engine state (*Runtime components) included, the tick, the pause and the scene edits
// not yet saved. The rebuilt engine loads it like a save, before its first tick, and the game goes on where it was.
// Its reader keeps what the new build still has and reports the rest (SaveGameContents::Dropped): a removed component,
// game resource or field, a field whose value its new type refuses, a removed game state (the game starts in its
// scene's start state). An added field keeps its default.
//   {..., "scope": "FastRestart", "tick": 1234, "paused": false, "scene_edits": {"entities": [...]}}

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
    bool Paused = false;
    // Play had started (Runtime::HasPlayStarted): false while the scene is still being edited before Play.
    bool Played = false;
    core::Json SceneEdits;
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
