#pragma once

#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Uuid.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

// One reflected field the user changed on a live entity (DevTools Inspector). The saved value is read
// from the world at save time.
struct SceneFieldEdit {
    core::Uuid EntityUuid{};
    std::string Component;
    std::string Field;
};

class SceneSerializer {
public:
    // v2 (2026-12-02): cameras face local +Z like every other entity (engine axis convention in AGENTS.md).
    // v1 scenes still load when they hold no Camera entity (nothing else changed meaning); v1 scenes with a
    // camera are rejected with a hint to run scripts/migrate_scene_camera_forward.py.
    // v3 (2026-12-03): physical light units (lux / lumens / nits, camera EV100; AGENTS.md rule 20). v1/v2 scenes
    // still load when they hold no light or Environment; others are rejected with a hint to run
    // scripts/migrate_scene_light_units.py.
    static constexpr int CurrentSchemaVersion = 3;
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

    // Patch-Back: rewrites only the edited fields inside the scene file that is already on disk and
    // keeps everything else (entity order, untouched entities and fields, values other people changed)
    // exactly as stored, so a DevTools save produces a minimal, mergeable diff. Live values the user did
    // not edit (simulated motion, runtime-spawned entities) never reach the file. An edited entity that
    // is missing from the file is appended whole. Fails (and writes nothing) when the file is missing or
    // not a valid scene; callers fall back to SaveSceneFile.
    [[nodiscard]] static bool PatchSceneFile(
        const World& SourceWorld,
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::span<const SceneFieldEdit> Edits,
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
