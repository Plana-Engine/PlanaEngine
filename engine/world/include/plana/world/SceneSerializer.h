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
    // The only scene format that loads; scripts/migrate_scenes.py converts older files. v3: lights use physical units
    // (lux / lumens / nits, camera EV100; ARCHITECTURE 3.3). v4: a child's Transform is relative to its parent and
    // the world pose is the runtime-only GlobalTransform. v5: every entity, camera and model faces -Z
    // (core::Axis::Forward; v4 faced +Z, so the step turns the whole scene 180 degrees about +Y).
    static constexpr i32 CurrentSchemaVersion = 5;

    // Every entity the scene holds: entities the running game made (World::IsSpawnedAtRuntime) are left out and links
    // to them are saved unset.
    [[nodiscard]] static core::Json ToJson(const World& SourceWorld);
    // Unsets every link in Components (a scene entry's "components", or one component's fields) that names an entity
    // the running game made: a scene never links to what it does not hold.
    static void ClearRuntimeLinks(const World& SourceWorld, core::Json& Components);
    // The components a scene entry of Entity holds, from its serialized components: all of them, or only Transform,
    // ChildOf and Prefab for a prefab instance root (loading brings in the rest from the prefab).
    [[nodiscard]] static core::Json SceneComponentsOf(
        const World& SourceWorld,
        EntityId Entity,
        const core::Json& SerializedComponents
    );

    [[nodiscard]] static core::Result<void> FromJson(World& TargetWorld, const core::Json& RootJson);

    // Non-destructive live reload matching entities by stable UUID (in-place field diff when
    // PreviousJson is provided, preserving runtime camera/motion state of untouched fields).
    [[nodiscard]] static core::Result<void> HotReloadFromJson(
        World& TargetWorld,
        const core::Json& RootJson,
        const core::Json* PreviousJson = nullptr
    );

    // A missing file is NotFound; a broken file or scene is InvalidData.
    [[nodiscard]] static core::Result<void> LoadSceneFile(
        World& TargetWorld,
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath
    );
};

}  // namespace plana::world
