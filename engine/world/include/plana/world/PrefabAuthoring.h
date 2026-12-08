#pragma once

#include <nlohmann/json.hpp>
#include <string>

#include "plana/world/Entity.h"

namespace plana::world {

class World;

// "Save as prefab": the `.prefab.json` content for Root and its descendants as they are now (scene fields only, like a
// scene save). Each entity gets a new prefab-local uuid and the links between them (ChildOf, entity references)
// follow; the root drops its ChildOf and its placement (an instance takes its own). Refused, with OutError, when an
// entity there is a prefab instance root or part of an instance (no nested prefabs yet) or refers to an entity outside
// the selection.
[[nodiscard]] bool BuildPrefabFromEntities(
    const World& Source,
    EntityId Root,
    nlohmann::json& OutPrefab,
    std::string& OutError
);

}  // namespace plana::world
