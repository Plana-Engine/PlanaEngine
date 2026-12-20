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
    // Scene, prefab and UI screen files hold only what a reader needs: a field equal to a fresh component's is left
    // out (a prefab instance entry keeps its non-Transform fields, which override the prefab), an entity whose uuid is
    // core::Uuid::FromName(NamePrefix + its name) leaves "uuid" out, and a reference to an entity of the same file is
    // its name.
    static void ToFileForm(const World& ComponentSource, core::Json& Document, std::string_view NamePrefix = {});
    // Undoes the naming of ToFileForm on a scene, prefab or UI screen document just read: an entity without "uuid"
    // gets core::Uuid::FromName(NamePrefix + its name), and an entity reference that is not a uuid is the name of an
    // entity of the file. FromJson, HotReloadFromJson and UiWorld refuse an entity left without a uuid (no name, or a
    // name shared in the file).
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

    [[nodiscard]] static core::Result<void> FromJson(World& TargetWorld, const core::Json& FileJson);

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
