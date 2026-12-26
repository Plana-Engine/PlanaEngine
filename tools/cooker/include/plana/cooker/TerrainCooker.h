#pragma once

// Cooks a terrain. <name>.terrain.json gives the size of the images beside it:
//   {"cell_size_m": 1.0, "lowest_m": 0.0, "highest_m": 80.0}
// <name>.terrain.heights.png is gray with 16 bits, black at lowest_m and white at highest_m, one pixel per corner of a
// cell. <name>.terrain.layers.png of the same size mixes up to four ground materials: red, green, blue and alpha are
// how much of the first to the fourth lies there. Without it the first covers everything.

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct TerrainDescription {
    f32 CellSizeM = 0.0f;
    f32 LowestM = 0.0f;
    f32 HighestM = 0.0f;
};

[[nodiscard]] core::Result<TerrainDescription> ParseTerrainDescription(std::string_view JsonText);

// LayersPng may be empty.
[[nodiscard]] core::Result<asset::TerrainAssetData> MakeTerrain(
    const TerrainDescription& Description,
    std::span<const u8> HeightsPng,
    std::span<const u8> LayersPng
);

struct TerrainCookSummary {
    std::string LogicalKey;
    std::string CookedRelativePath;
    std::string ManifestPath;
    bool SkippedUpToDate = false;
    u32 SampleCountX = 0;
    u32 SampleCountZ = 0;
    std::vector<std::string> CompanionFiles;  // the images it was made from
};

[[nodiscard]] bool IsTerrainFileName(std::string_view FileName);

[[nodiscard]] core::Result<TerrainCookSummary> CookTerrainFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    std::string_view LogicalKey,
    bool Force
);

}  // namespace plana::cooker
