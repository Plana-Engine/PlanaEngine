#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "plana/cooker/WaterFlowSimulation.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"

namespace plana::cooker {

struct CookedTerrain {
    std::vector<core::Vec3> Triangles;
    std::string Identity;  // changes with the terrain
};

[[nodiscard]] core::Result<CookedTerrain> LoadCookedTerrain(
    const std::filesystem::path& CookedDirectory,
    const std::string& ModelKey,
    core::JobSystem& Jobs
);

// The highest ground in each cell. Triangles: three corners each.
[[nodiscard]] core::Result<WaterTerrain> MeasureTerrain(std::span<const core::Vec3> Triangles, f32 CellSizeM);

}  // namespace plana::cooker
