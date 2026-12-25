#pragma once

// Bakes where a river runs, ahead of time like a navigation mesh. A <name>.water.json names an already cooked terrain
// model and the places where water rises; the cook runs WaterFlowSimulation on it until the flow settles and stores
// height, depth, velocity and foam per cell (plana/asset/WaterFlowMap.h), and the mesh of the water surface under
// <key>/surface:
//   {"terrain": "game://models/stream.glb", "cell_size_m": 0.1,
//    "sources": [{"position_xz_m": [1.8, 2.2], "radius_m": 1.2, "flow_cubic_m_per_sec": 1.4}]}
// Only the highest ground at each spot counts, so a bridge or an overhang in the terrain model blocks the water.

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/WaterFlowMap.h"
#include "plana/cooker/WaterFlowSimulation.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct WaterFlowDescription {
    std::string Terrain;
    f32 CellSizeM = 0.0f;
    f32 ManningRoughness = 0.04f;  // a stream over gravel and rocks; smooth concrete is 0.012
    f32 MaxDurationSec = 1200.0f;
    std::vector<WaterSource> Sources;
};

[[nodiscard]] core::Result<WaterFlowDescription> ParseWaterFlowDescription(std::string_view JsonText);

struct BakedWaterFlow {
    asset::WaterFlowMap Map;
    f64 SimulatedSec = 0.0;
};

// Triangles: three corners each, in the space of the terrain model.
[[nodiscard]] core::Result<BakedWaterFlow> BakeWaterFlow(
    const WaterFlowDescription& Description,
    std::span<const core::Vec3> Triangles,
    core::JobSystem& Jobs
);

struct WaterFlowCookOptions {
    bool ForceRecook = false;
    std::string LogicalKey;
};

struct WaterFlowCookSummary {
    std::string LogicalKey;
    std::string CookedRelativePath;
    std::string SurfaceMeshKey;
    bool SkippedUpToDate = false;
    u32 CellCountX = 0;
    u32 CellCountZ = 0;
    f64 SimulatedSec = 0.0;
    std::string ManifestPath;
};

[[nodiscard]] bool IsWaterFlowFileName(std::string_view FileName);

[[nodiscard]] core::Result<WaterFlowCookSummary> CookWaterFlowFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const WaterFlowCookOptions& Options = {}
);

}  // namespace plana::cooker
