#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

class SceneSerializer {
public:
    static constexpr i32 CurrentSchemaVersion = 5;

    [[nodiscard]] static core::Json ToJson(const World& SourceWorld);
    static void ClearRuntimeLinks(const World& SourceWorld, core::Json& Components);
    // Scene and prefab files hold only what differs from a fresh component: drops every field equal to its default
    // (a prefab instance entry keeps its non-Transform fields, which override the prefab, as they are).
    static void DropDefaultFields(const World& SourceWorld, core::Json& Document);
    [[nodiscard]] static core::Json SceneComponentsOf(
        const World& SourceWorld,
        EntityId Entity,
        const core::Json& SerializedComponents
    );

    [[nodiscard]] static core::Result<void> FromJson(World& TargetWorld, const core::Json& RootJson);

    [[nodiscard]] static core::Result<void> HotReloadFromJson(
        World& TargetWorld,
        const core::Json& RootJson,
        const core::Json* PreviousJson = nullptr
    );

    [[nodiscard]] static core::Result<void> LoadSceneFile(
        World& TargetWorld,
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath
    );
};

}  // namespace plana::world
