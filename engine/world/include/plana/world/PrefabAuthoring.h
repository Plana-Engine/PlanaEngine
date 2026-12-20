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

[[nodiscard]] core::Result<core::Json> BuildPrefabFromEntities(const World& Source, EntityId Root);

struct PrefabInstanceInfo {
    EntityId Root{};
    core::PrefabPath Prefab;
    usize LiveInstanceCount = 0;
};

[[nodiscard]] bool FindPrefabInstanceOf(const World& Source, EntityId Entity, PrefabInstanceInfo& OutInfo);

// True for an entity a prefab instance brought along, except the instance's root.
[[nodiscard]] bool IsPrefabInstanceMember(const World& Source, EntityId Entity);

// Copies an entity with its children, under the same parent and with new uuids; links between the copied entities point
// to the copies. The copy of a prefab instance is an instance of the same prefab. Returns the copies, the root first.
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

[[nodiscard]] core::Json TakeInstanceEdits(const World& Source, SceneEditSet& Edits);
[[nodiscard]] core::Result<void> ApplyInstanceEdits(World& Target, const core::Json& InstanceEdits);

}  // namespace plana::world
