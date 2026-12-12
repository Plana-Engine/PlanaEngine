#pragma once

#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/Prefab.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class SceneEditSet;
class World;

// "Save as prefab": the `.prefab.json` content for Root and its descendants as they are now (scene fields only, like a
// scene save). Each entity gets a new prefab-local uuid and the links between them (ChildOf, entity references)
// follow; the root drops its ChildOf and its placement (an instance takes its own). Refused when an entity there
// is a prefab instance root or part of an instance (no nested prefabs yet) or refers to an entity outside the
// selection.
[[nodiscard]] core::Result<core::Json> BuildPrefabFromEntities(const World& Source, EntityId Root);

// The prefab instance an entity belongs to.
struct PrefabInstanceInfo {
    EntityId Root{};
    core::PrefabPath Prefab;
    // Live instances of that prefab in the world (this one included): how many a saved edit reaches.
    usize LiveInstanceCount = 0;
};

// The instance Entity is the root or a member of; false when it is not part of one. DevTools and agents show it before
// a save, since saving writes edits made inside an instance into the prefab (TakePrefabPatchBacks).
[[nodiscard]] bool FindPrefabInstanceOf(const World& Source, EntityId Entity, PrefabInstanceInfo& OutInfo);

// One prefab file that instance edits change when the scene is saved.
struct PrefabPatchBack {
    core::PrefabPath Prefab;
    // The whole file with the edits in, checked like any prefab file.
    core::Json NewFile;
    // Live instances of the prefab (all of them take the change through hot reload).
    usize InstanceCount = 0;
};

// "Edit the original from any instance": moves the recorded edits of prefab instance entities out of Edits into the
// prefab files they came from, one PrefabPatchBack per changed file (sorted by path). Every field change, added or
// removed component, name or tag of an entity inside an instance goes to its entity in the file, and so does a
// deleted entity (with its children); on an instance root only what the instance itself owns stays in Edits (its
// placement, ChildOf, Prefab, name, tag and the reference fields that link out of the instance). Links to entities of
// the same instance become prefab-local uuids. The files are read through Vfs as they are on disk. All or nothing: when
// any changed file would fail the prefab checks (a link out of the instance, an entity the file no longer has), Edits
// is left unchanged and the error says why. Nothing is written: the caller writes NewFile and reloads the prefab
// (PrefabLibrary::Reload).
[[nodiscard]] core::Result<std::vector<PrefabPatchBack>> TakePrefabPatchBacks(
    const World& Source,
    const platform::VirtualFileSystem& Vfs,
    SceneEditSet& Edits
);

// The edits a scene file cannot hold, for a replay's start state: moves out of Edits every field change and removed
// component of an entity inside a prefab instance, and of an instance root all but what the instance owns (see
// TakePrefabPatchBacks), and returns them as {"<uuid>": {"name"?, "components": {...}, "removed_components": [...]}}.
// Spawned and destroyed entities stay (the scene file holds those). ApplyInstanceEdits makes them again after the
// scene loads.
[[nodiscard]] core::Json TakeInstanceEdits(const World& Source, SceneEditSet& Edits);
// Makes the edits TakeInstanceEdits returned on the entities of Target; a missing entity or a refused value fails with
// the entity's uuid.
[[nodiscard]] core::Result<void> ApplyInstanceEdits(World& Target, const core::Json& InstanceEdits);

}  // namespace plana::world
