#pragma once

#include <array>
#include <optional>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::asset {

// A terrain is drawn and collides in square tiles.
inline constexpr u32 TerrainTileCells = 64;
inline constexpr u32 MaxTerrainSamplesPerSide = 8193;
inline constexpr u32 TerrainLayerCount = MaxMaterialLayers;

// Refuses a size that does not split into whole tiles.
[[nodiscard]] core::Result<void> CheckTerrainHeader(const TerrainHeaderBinaryDescription& Header);

// The tiles along +X and +Z.
[[nodiscard]] core::UVec2 CountTerrainTiles(const TerrainHeaderBinaryDescription& Header) noexcept;

[[nodiscard]] f32 TerrainHeightM(const TerrainAssetData& Terrain, u32 X, u32 Z) noexcept;

// Where the corner of a cell is, in the space of the terrain.
[[nodiscard]] core::Vec3 TerrainCornerM(const TerrainAssetData& Terrain, u32 X, u32 Z) noexcept;

// From the heights around the corner, so tiles agree about it along their edges.
[[nodiscard]] core::Vec3 TerrainCornerNormal(const TerrainAssetData& Terrain, u32 X, u32 Z) noexcept;

struct TerrainSample {
    f32 HeightM = 0.0f;
    core::Vec3 Normal = core::Axis::Up;
    std::array<f32, TerrainLayerCount> LayerWeights{};  // add up to 1
};

// The surface above or below a position in the space of the terrain: the same two triangles per cell that are drawn and
// collide. Empty beside the terrain.
[[nodiscard]] std::optional<TerrainSample> SampleTerrain(
    const TerrainAssetData& Terrain,
    const core::Vec2& PositionXzM
);

}  // namespace plana::asset
