#pragma once

// Save files: the game decides what a save holds. A save keeps the scene the game is in, its flow state
// (GameStateResource), every game resource it registered (plana/world/GameResource.h: keys found, the checkpoint
// reached) by type name, and every entity it marked with SavedComponent, with its children (a door's state, a chaser's
// position, an item dropped while playing). IGameModule has no save hooks: what a save leaves out comes back as the
// scene file has it. A game system asks for a save or a load with a request; the runtime does it as soon as the tick
// ends:
//   WorldRef.SendRequest(gameplay::SaveGameRequest{.Slot = "checkpoint"_id});   // the tick's end state
//   WorldRef.SendRequest(gameplay::LoadGameRequest{.Slot = "checkpoint"_id});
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
// 'saves://<slot>.save.json' (platform::VfsConfig::SaveDirectory); an old file is brought up to date by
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

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/GameResource.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

// Writes the game as the tick leaves it into Slot's save file once the tick ends. Taken by runtime.save_game; the
// last one of a tick wins.
struct SaveGameRequest {
    core::StringId Slot;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Loads Slot's save file once the tick ends (after a SaveGameRequest of the same tick), in place of any
// SceneLoadRequest of that tick. Taken by runtime.save_game; the last one of a tick wins.
struct LoadGameRequest {
    core::StringId Slot;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Marks an entity, with its children, for saving (above). Put it on scene entities in the scene file or prefab, or on
// what the game spawns.
struct SavedComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The schema_version save files are written with.
[[nodiscard]] i32 GetSaveSchemaVersion() noexcept;

// 'saves://<Slot>.save.json'; a slot name is 1 to 64 of a-z, 0-9, '_' and '-' (InvalidData otherwise), so it is a
// file name on every platform.
[[nodiscard]] core::Result<std::string> GetSaveSlotPath(core::StringId Slot);

// What a save holds (above).
enum class SaveScope : u8 {
    // A player's save: the entities the game marked Saved and their saved fields; read strictly.
    Game,
    // Fast Restart: everything a tick leaves, read by a build that may have changed since.
    FastRestart,
};

// What a FastRestart save keeps of the runtime besides the world.
struct FastRestartRun {
    // RuntimeStats::SimTicksExecuted: the next tick's number, so MakeTickRandom goes on with the same values.
    u64 Tick = 0;
    // Runtime::IsSimulationPaused.
    bool Paused = false;
    // Runtime::GetSceneEdits (world::SceneEditSet::ToJson), so scene_save still writes them.
    core::Json SceneEdits;
};

// The save of Source in the scene Scene (a content path: InvalidData for anything else).
[[nodiscard]] core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene);
// The FastRestart save of Source in the scene Scene, with Run.
[[nodiscard]] core::Result<core::Json> SaveGameToJson(
    const world::World& Source,
    std::string_view Scene,
    const FastRestartRun& Run
);

// A save file read and checked against the game that loads it, not yet applied.
struct SaveGameContents {
    SaveScope Scope = SaveScope::Game;
    core::ScenePath Scene;
    // Game: the flow state to enter. FastRestart: the state the game is in. Empty when the save has none.
    core::StringId GameState;
    // The saved game resources, put in after the scene loads.
    std::vector<world::GameResourceSetter> GameResources;

    // A saved entity: its serialized components (World::SerializeEntity), checked against the game's components.
    struct Entity {
        core::Uuid Id;
        std::string Name;
        core::Json Components;
        // FastRestart: its engine state (write-owned components), put back by the runtime after Components.
        core::Json EngineState;
        bool SpawnedAtRuntime = false;
    };
    std::vector<Entity> Entities;

    // A player that comes back steering a saved entity.
    struct Player {
        u32 Slot = 0;
        core::Uuid Controlled;
    };
    std::vector<Player> Players;

    // World::GetUuidCounter when saved, so later spawns get the Uuids they got in the saved run.
    u64 UuidCounter = 0;

    // FastRestart only.
    FastRestartRun Run;
    // FastRestart only: what this build could not take, one line each, sorted.
    std::vector<std::string> Dropped;
};

// Brings Root up to the current schema version and reads it against Target (the game that loads it), as a save of
// Scope (a file of another scope is InvalidData). Game: a state or a game resource Target does not register is
// InvalidData, a file from a newer build Unsupported. FastRestart: what Target no longer has is left out and listed in
// Dropped first. Nothing of Target changes.
[[nodiscard]] core::Result<SaveGameContents> SaveGameFromJson(
    core::Json Root,
    const world::World& Target,
    SaveScope Scope
);

// Registers SavedComponent, SaveGameRequest and LoadGameRequest (Runtime::Initialize).
void RegisterSaveGameTypes(world::World& TargetWorld);

}  // namespace plana::gameplay
