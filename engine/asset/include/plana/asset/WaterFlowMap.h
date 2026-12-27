#pragma once

#include <optional>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::asset {

struct WaterFlowCell {
    f32 SurfaceHeightM = 0.0f;  // the ground where the cell is dry
    f32 DepthM = 0.0f;  // 0 where the cell is dry
    f32 VelocityXMps = 0.0f;
    f32 VelocityZMps = 0.0f;
    f32 Foam = 0.0f;  // part of the surface that is white, 0 to 1
    bool operator==(const WaterFlowCell&) const = default;
};
static_assert(sizeof(WaterFlowCell) == 20, "WaterFlowCell must be 20 bytes");

struct WaterFlowHeaderBinaryDescription {
    u32 CellCountX = 0;
    u32 CellCountZ = 0;
    f32 CellSizeM = 0.0f;
    f32 MinXM = 0.0f;
    f32 MinZM = 0.0f;
};
static_assert(sizeof(WaterFlowHeaderBinaryDescription) == 20, "WaterFlowHeaderBinaryDescription must be 20 bytes");

// Baked river flow in the space of the terrain model it was cooked from, one cell after another along +X, then +Z.
struct WaterFlowMap {
    WaterFlowHeaderBinaryDescription Header;
    std::vector<WaterFlowCell> Cells;
};

[[nodiscard]] core::Result<WaterFlowMap> ReadWaterFlowMap(std::span<const u8> ContainerBytes);

struct WaterFlowSample {
    f32 SurfaceHeightM = 0.0f;
    f32 DepthM = 0.0f;
    core::Vec2 VelocityXzMps{0.0f, 0.0f};
    f32 Foam = 0.0f;
};

// Empty on dry ground and outside the map.
[[nodiscard]] std::optional<WaterFlowSample> SampleWaterFlow(const WaterFlowMap& Map, const core::Vec2& PositionXzM);

// Up to where a river wets its banks and what stands in it, in the space and the cells of its map.
struct RiverBanks {
    core::Vec3 MinM{0.0f, 0.0f, 0.0f};  // of the box around all cells, from the deepest ground to above the water
    core::Vec3 MaxM{0.0f, 0.0f, 0.0f};
    core::UVec2 CellCount{0u, 0u};
    // The surface of the water; beside it, a quarter meter lower for every meter away. -1 at the bottom of the box, 1
    // at its top.
    std::vector<f32> WetHeights;
};

// Empty for a map without water.
[[nodiscard]] std::optional<RiverBanks> FindRiverBanks(const WaterFlowMap& Map);

}  // namespace plana::asset
