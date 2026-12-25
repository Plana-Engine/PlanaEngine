#pragma once

// Bakes when the waves of the sea get to each place of a beach. A <name>.shore.json names an already cooked terrain
// model, where the waves go and the heights of the sea between which the tide moves:
//   {"terrain": "game://models/beach.gltf", "cell_size_m": 0.5, "wave_direction_xz": [0, -1],
//    "lowest_level_m": -1.0, "highest_level_m": 1.5}
// Waves are slower in shallow water, so they turn toward the beach and get to a bay later than to the cape beside it.
// The terrain has to reach out to water where the waves do not feel the bottom, about 8 m deep.

#include <span>
#include <string>
#include <string_view>

#include "plana/asset/SeaShoreMap.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct SeaShoreDescription {
    std::string Terrain;
    f32 CellSizeM = 0.0f;
    core::Vec2 WaveDirectionXz{0.0f, -1.0f};
    f32 LowestLevelM = 0.0f;
    f32 HighestLevelM = 0.0f;
    f32 LevelStepM = 0.5f;
};

[[nodiscard]] core::Result<SeaShoreDescription> ParseSeaShoreDescription(std::string_view JsonText);

// Triangles: three corners each, in the space of the terrain model.
[[nodiscard]] core::Result<asset::SeaShoreMap> BakeSeaShore(
    const SeaShoreDescription& Description,
    std::span<const core::Vec3> Triangles,
    core::JobSystem& Jobs
);

struct SeaShoreCookOptions {
    bool ForceRecook = false;
    std::string LogicalKey;
};

struct SeaShoreCookSummary {
    std::string LogicalKey;
    std::string CookedRelativePath;
    std::string ManifestPath;
    u32 CellCountX = 0;
    u32 CellCountZ = 0;
    u32 LevelCount = 0;
};

[[nodiscard]] bool IsSeaShoreFileName(std::string_view FileName);

[[nodiscard]] core::Result<SeaShoreCookSummary> CookSeaShoreFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const SeaShoreCookOptions& Options = {}
);

}  // namespace plana::cooker
