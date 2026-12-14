#pragma once

// Save files: the game decides what a save holds by what it registers. A save keeps the scene the game is in, its flow
// state (GameStateResource) and every game resource it registered (plana/world/GameResource.h: keys found, doors
// opened, the checkpoint reached) by type name. IGameModule has no save hooks: what is not in a game resource is
// rebuilt by loading the scene again. A game system asks for a save or a load with a request; the runtime does it as
// soon as the tick ends:
//   WorldRef.SendRequest(gameplay::SaveGameRequest{.Slot = "checkpoint"_id});   // the tick's end state
//   WorldRef.SendRequest(gameplay::LoadGameRequest{.Slot = "checkpoint"_id});
// Loading reads and checks the whole file first and leaves the running game as it is when it is broken, missing or
// names something this game no longer has (the error is logged). Otherwise it loads the saved scene (World::Clear
// puts every game resource back to its default), puts the saved values in, and enters the saved state on the next
// tick, as a SceneLoadRequest with NextState does. A file is 'saves://<slot>.save.json' (platform::VfsConfig::
// SaveDirectory); an old file is brought up to date by core::UpgradeSchemaVersion before it is read.
//   {"schema_version": 1, "scene": "game://scenes/house.scene.json", "game_state": "Playing",
//    "game_resources": {"CollectedKeys": {"count": 2}}}

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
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

// The schema_version save files are written with.
[[nodiscard]] i32 GetSaveSchemaVersion() noexcept;

// 'saves://<Slot>.save.json'; a slot name is 1 to 64 of a-z, 0-9, '_' and '-' (InvalidData otherwise), so it is a
// file name on every platform.
[[nodiscard]] core::Result<std::string> GetSaveSlotPath(core::StringId Slot);

// The save of Source in the scene Scene (a content path: InvalidData for anything else).
[[nodiscard]] core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene);

// A save file read and checked against the game that loads it, not yet applied.
struct SaveGameContents {
    core::ScenePath Scene;
    // The flow state to enter; empty when the save has none.
    core::StringId GameState;
    // The saved game resources, put in after the scene loads.
    std::vector<world::GameResourceSetter> GameResources;
};

// Brings Root up to the current schema version and reads it against Target (the game that loads it): a state or a
// game resource Target does not register is InvalidData, a file from a newer build Unsupported. Nothing changes.
[[nodiscard]] core::Result<SaveGameContents> SaveGameFromJson(core::Json Root, const world::World& Target);

// Registers SaveGameRequest and LoadGameRequest (Runtime::Initialize).
void RegisterSaveGameTypes(world::World& TargetWorld);

}  // namespace plana::gameplay
