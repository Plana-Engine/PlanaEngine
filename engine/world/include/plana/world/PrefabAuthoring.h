#pragma once

#include <map>
#include <optional>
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
    usize LiveInstanceCount = 0;
};

[[nodiscard]] std::optional<PrefabInstanceInfo> FindPrefabInstanceOf(const World& Source, EntityId Entity);

[[nodiscard]] bool IsPrefabInstanceMember(const World& Source, EntityId Entity);

[[nodiscard]] core::Result<std::vector<EntityId>> DuplicateEntity(World& Target, EntityId Root);

struct PrefabPatchBack {
    core::PrefabPath Prefab;
    core::Json NewFile;
    usize InstanceCount = 0;
};

[[nodiscard]] core::Result<std::vector<PrefabPatchBack>> TakePrefabPatchBacks(
    const World& Source,
    const platform::VirtualFileSystem& Vfs,
    SceneEditSet& Edits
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
