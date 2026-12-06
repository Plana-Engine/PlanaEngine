#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

class SceneSerializer {
public:
    // The only scene format that loads; scripts/migrate_scenes.py converts older files. v3: cameras face local +Z
    // like every entity and lights use physical units (lux / lumens / nits, camera EV100; ARCHITECTURE 3.3). v4: a
    // child's Transform is relative to its parent and the world pose is the runtime-only GlobalTransform.
    static constexpr i32 CurrentSchemaVersion = 4;

    [[nodiscard]] static nlohmann::json SaveToJson(const World& SourceWorld);

    [[nodiscard]] static bool LoadFromJson(World& TargetWorld, const nlohmann::json& RootJson, std::string& OutError);

    // Non-destructive live reload matching entities by stable UUID (in-place field diff when
    // PreviousJson is provided, preserving runtime camera/motion state of untouched fields).
    [[nodiscard]] static bool HotReloadFromJson(
        World& TargetWorld,
        const nlohmann::json& RootJson,
        std::string& OutError,
        const nlohmann::json* PreviousJson = nullptr
    );

    [[nodiscard]] static bool LoadSceneFile(
        World& TargetWorld,
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
};

}  // namespace plana::world
