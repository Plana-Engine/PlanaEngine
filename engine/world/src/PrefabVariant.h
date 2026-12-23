#pragma once

#include <functional>
#include <set>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Uuid.h"
#include "plana/world/Prefab.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

using PrefabFileReader = std::function<core::Result<core::Json>(const core::PrefabPath&)>;

[[nodiscard]] PrefabFileReader MakePrefabFileReader(const platform::VirtualFileSystem& Files);

// A prefab file with its links resolved to uuids and, for a variant, everything of its base prefab filled in.
struct WholePrefab {
    core::Json Document;
    std::vector<core::PrefabPath> Bases;  // the nearest first
};

[[nodiscard]] core::Result<WholePrefab> FillInBasePrefab(
    const World& ComponentSource,
    const PrefabFileReader& ReadFile,
    const core::PrefabPath& Path,
    const core::Json& FileJson
);

[[nodiscard]] core::Result<PrefabTemplate> CheckWholePrefab(
    const World& ComponentSource,
    const core::PrefabPath& Path,
    WholePrefab Whole
);

[[nodiscard]] core::Result<PrefabTemplate> ReadTemplate(
    const World& ComponentSource,
    const PrefabFileReader& ReadFile,
    const core::PrefabPath& Path,
    const core::Json& FileJson
);

// Erases the entities and everything under them.
void EraseEntities(core::Json& Document, std::set<core::Uuid> Erased);

}  // namespace plana::world
