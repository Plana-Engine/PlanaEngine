#pragma once

#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {

class World;

// Authored scene changes (agent entity_spawn / entity_patch, DevTools Inspector edits), recorded at the moment they are
// made. Saving applies them to the scene file, so a save writes what was asked for and never a value the simulation
// moved afterwards (AGENTS.md rule `shared-editor-commands`). Each recorded value is copied from the world right
// after the change, before any tick runs. Only saved (non-Transient) fields are kept. Changes to entities the running
// game made (World::IsSpawnedAtRuntime) are not recorded, and recorded links to them are kept unset: no scene file
// holds them.
class SceneEditSet {
public:
    // What was recorded for one entity.
    struct EntityEdits {
        bool Spawned = false;
        bool Destroyed = false;
        // Spawned under the uuid of an entity destroyed earlier, which the file may hold.
        bool ReplacesFileEntry = false;
        // Spawned: the whole scene entry. Otherwise: "name" when changed.
        core::Json Header = core::Json::MakeObject();
        // Component -> changed fields (entities that are not spawned; a spawned one keeps them in Header).
        std::map<std::string, core::Json> ChangedFields;
        std::set<std::string> RemovedComponents;
    };

    // A new entity: its whole scene entry. Later edits to it update that entry.
    void RecordSpawn(const World& SourceWorld, EntityId Entity);
    // Changed fields (scene JSON keys) of one component. Only those fields are kept, never the rest of the
    // component, so a value the simulation moved is never saved; a component the file lacks gets just them. A
    // component removed and added back is kept whole, so none of the file's old values come back.
    void RecordFields(
        const World& SourceWorld,
        EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    // Name and tag (they live in the scene entry header, not under "components").
    void RecordName(const World& SourceWorld, EntityId Entity);
    void RecordComponentRemoved(const core::Uuid& EntityUuid, std::string_view Component);
    void RecordDestroyed(const core::Uuid& EntityUuid);

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Entities.empty();
    }
    [[nodiscard]] usize GetEntityCount() const noexcept {
        return Entities.size();
    }
    void Clear() noexcept {
        Entities.clear();
    }
    // Counts every Record* call since construction; Clear() keeps it. A changed count means the world was edited
    // (the input recording notes it: a replay does not repeat edits made after it started).
    [[nodiscard]] u64 GetRecordCount() const noexcept {
        return RecordCount;
    }

    // Every entity's edits by uuid. Prefab save-back (PrefabAuthoring.h) moves the edits of instance entities out of
    // the scene's set into one per prefab file with these and SetEntityEdits.
    [[nodiscard]] const std::map<core::Uuid, EntityEdits>& GetEntityEdits() const noexcept {
        return Entities;
    }
    // Replaces the edits of one entity; empty edits (nothing recorded) drop it.
    void SetEntityEdits(const core::Uuid& EntityUuid, EntityEdits Edits);

    // Applies every change to a parsed .scene.json (entities matched by "uuid"). An edited entity that is
    // neither in the file nor spawned through this set is left out and listed in OutSkipped.
    void ApplyTo(core::Json& SceneRoot, std::vector<core::Uuid>& OutSkipped) const;

    // {"entities": [{"uuid", "spawned", "destroyed", "components": [...], "removed_components": [...]}]}
    [[nodiscard]] core::Json Inspect() const;

    // Every recorded edit, for a Fast Restart to carry them over (plana/gameplay/SaveGame.h); FromJson reads it back.
    //   {"entities": [{"uuid", "spawned", "destroyed", "replaces_file_entry", "header": {...},
    //                  "changed_fields": {"<Component>": {...}}, "removed_components": [...]}]}
    [[nodiscard]] core::Json ToJson() const;
    [[nodiscard]] static core::Result<SceneEditSet> FromJson(const core::Json& Root);

private:
    std::map<core::Uuid, EntityEdits> Entities;
    u64 RecordCount = 0;
};

}  // namespace plana::world
