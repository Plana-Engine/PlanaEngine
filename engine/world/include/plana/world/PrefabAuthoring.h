#pragma once

#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

// The uuid that an entity gets in the prefab file made from it.
[[nodiscard]] core::Uuid MakePrefabLocalUuid(const core::Uuid& EntityUuid);
[[nodiscard]] core::Result<core::Json> BuildPrefabFromEntities(const World& Source, EntityId Root);

struct EntityFields {
    EntityId Entity{};
    core::Json Components;
};

// For every other entity that links to a key of Moved: the linking fields, with the value of that key instead.
[[nodiscard]] std::vector<EntityFields> FindMovedLinks(
    const World& Source,
    const std::map<core::Uuid, core::Uuid>& Moved
);

struct PrefabInstanceInfo {
    EntityId Root{};
    core::PrefabPath Prefab;
    // The uuid the entity has in the prefab file.
    core::Uuid LocalUuid{};
    usize LiveInstanceCount = 0;
};

struct EntityCopies {
    // One for each root, in the same order.
    std::vector<EntityId> Roots;
    std::vector<EntityId> All;
};

[[nodiscard]] std::optional<PrefabInstanceInfo> FindPrefabInstanceOf(const World& Source, EntityId Entity);

[[nodiscard]] bool IsPrefabInstanceMember(const World& Source, EntityId Entity);

// Removed are all the entities that go with it: a part of an instance that goes as a whole is no change of its own.
void RecordDespawnedWith(SceneEditSet& Edits, const World& Source, EntityId Entity, std::span<const EntityId> Removed);

// A prefab file holds its parts, their parents and their links; an edit of a part it could not hold is refused.
[[nodiscard]] core::Result<void> CheckPartStaysInInstance(
    const World& Source,
    EntityId Part,
    const core::Json& Components,
    std::span<const std::string> RemovedComponents
);
[[nodiscard]] core::Result<void> CheckPartsCanGo(const World& Source, std::span<const EntityId> Removed);

// Each root with its children, as text that PasteEntities puts into this world or another one, also after they are
// gone.
[[nodiscard]] core::Result<core::Json> CopyEntities(const World& Source, std::span<const EntityId> Roots);
// Makes new entities of what CopyEntities gave. A link to anything copied leads to its copy, and one to an entity that
// Target does not have is cleared. A root without a parent there goes under ParentOfOrphans, when that is alive.
[[nodiscard]] core::Result<EntityCopies> PasteEntities(
    World& Target,
    const core::Json& Copied,
    EntityId ParentOfOrphans
);
// Copies each root with its children. A link to anything copied leads to its copy.
[[nodiscard]] core::Result<EntityCopies> DuplicateEntities(World& Target, std::span<const EntityId> Roots);

struct PrefabFileChange {
    core::PrefabPath Prefab;
    core::Json NewFile;  // as it is written
    usize InstanceCount = 0;
    // Values that instances set differently: the newest of each is in NewFile, these are not.
    usize OverruledCount = 0;
};

[[nodiscard]] core::Result<std::vector<PrefabFileChange>> TakePrefabFileChanges(
    const World& Source,
    const platform::VirtualFileSystem& Vfs,
    SceneEditSet& Edits
);

[[nodiscard]] bool IsPrefabVariantFile(const core::Json& FileJson);
[[nodiscard]] core::Json MakeEmptyPrefabVariant(const core::PrefabPath& Base);

// The prefabs that the file at Path is a variant of, the nearest first, as far as their files can be read.
[[nodiscard]] std::vector<core::PrefabPath> ListBasePrefabs(
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Path
);

// The prefab file with its links as uuids and, for a variant, everything of its base prefab filled in.
[[nodiscard]] core::Result<core::Json> ReadWholePrefabJson(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Path,
    const core::Json& FileJson
);

// The other way: Whole as a file. When the file at Original is a variant, only what differs from its base.
[[nodiscard]] core::Result<core::Json> MakePrefabFileJson(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Original,
    core::Json Whole
);

// Fails when a variant of Base would no longer read with the new file of Base.
[[nodiscard]] core::Result<void> CheckPrefabVariants(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Base,
    const core::Json& NewBaseFile
);

// Takes out of Edits what the prefab files hold of the live instances.
[[nodiscard]] SceneEditSet TakeInstanceEdits(
    const World& Source,
    const platform::VirtualFileSystem& Vfs,
    SceneEditSet& Edits
);
[[nodiscard]] core::Result<void> ApplyInstanceEdits(World& Target, const SceneEditSet& InstanceEdits);

struct EditedScene {
    core::Json Scene;
    // What the prefab files hold of the scene's instances, so the scene file cannot.
    SceneEditSet InstanceEdits;
    // The edited entities that neither the scene nor its instances have.
    std::vector<core::Uuid> Skipped;
};

[[nodiscard]] EditedScene PutEditsIntoScene(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    core::Json Scene,
    SceneEditSet Edits
);

}  // namespace plana::world
