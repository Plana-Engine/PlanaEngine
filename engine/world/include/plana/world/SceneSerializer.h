#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/SceneEditSet.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

class SceneSerializer {
public:
    static constexpr i32 CurrentSchemaVersion = 5;

    [[nodiscard]] static core::Json ToJson(const World& SourceWorld);
    [[nodiscard]] static core::Json MakeSceneEntry(const World& SourceWorld, EntityId Entity);
    static void ClearRuntimeLinks(const World& SourceWorld, core::Json& Components);
    static void DropDefaultFields(const World& ComponentSource, core::Json& Document);
    static void ToFileForm(const World& ComponentSource, core::Json& Document, std::string_view NamePrefix = {});
    [[nodiscard]] static core::Result<void> ResolveFileNames(
        const World& ComponentSource,
        core::Json& Document,
        std::string_view NamePrefix = {}
    );
    [[nodiscard]] static core::Json SceneComponentsOf(
        const World& SourceWorld,
        EntityId Entity,
        const core::Json& SerializedComponents
    );

    // Leaves TargetWorld as it was when the scene or an edit of its prefab instances does not load.
    [[nodiscard]] static core::Result<void> FromJson(
        World& TargetWorld,
        const core::Json& FileJson,
        const SceneEditSet& InstanceEdits = {}
    );

    [[nodiscard]] static core::Result<void> HotReloadFromJson(
        World& TargetWorld,
        const core::Json& FileJson,
        const core::Json* PreviousFileJson = nullptr
    );

    [[nodiscard]] static core::Result<void> LoadSceneFile(
        World& TargetWorld,
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath
    );
};

}  // namespace plana::world
