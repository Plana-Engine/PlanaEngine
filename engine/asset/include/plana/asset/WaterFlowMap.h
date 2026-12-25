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
};

// Empty on dry ground and outside the map.
[[nodiscard]] std::optional<WaterFlowSample> SampleWaterFlow(const WaterFlowMap& Map, const core::Vec2& PositionXzM);

}  // namespace plana::asset
