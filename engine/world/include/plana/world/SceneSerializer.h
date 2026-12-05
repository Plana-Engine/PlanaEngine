#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

class SceneSerializer {
public:
    // v2 (2026-12-02): cameras face local +Z like every other entity (engine axis convention in AGENTS.md).
    // v1 scenes still load when they hold no Camera entity (nothing else changed meaning); v1 scenes with a
    // camera are rejected as no longer supported.
    // v3 (2026-12-03): physical light units (lux / lumens / nits, camera EV100; ARCHITECTURE 3.3). v1/v2 scenes
    // still load when they hold no light or Environment; others are rejected as no longer supported.
    // v4 (2026-12-05): a child's Transform position / rotation / scale are relative to its parent; local_offset and
    // local_rotation are gone, and the world pose is the runtime-only GlobalTransform. v3 scenes still load when no
    // entity has a parent; others are rejected with a pointer to scripts/migrate_scenes.py.
    static constexpr int CurrentSchemaVersion = 4;
    static constexpr int MinCameraFreeSchemaVersion = 1;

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
