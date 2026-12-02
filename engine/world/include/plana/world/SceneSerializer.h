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
    // camera are rejected with a hint to run scripts/migrate_scene_camera_forward.py.
    static constexpr int CurrentSchemaVersion = 2;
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

    [[nodiscard]] static bool SaveSceneFile(
        const World& SourceWorld,
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );

    [[nodiscard]] static bool LoadSceneFile(
        World& TargetWorld,
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );

    [[nodiscard]] static bool HotReloadSceneFile(
        World& TargetWorld,
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
};

}  // namespace plana::world
