#pragma once

#include <string>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/Terrain.h"
#include "plana/core/Math.h"
#include "plana/landscape/LandscapeComponents.h"

namespace plana::render_extract {

// One square of TerrainTileCells cells, in the space of the terrain. Coarser levels leave out corners; a skirt hangs
// from the edges, so that no gap shows between two levels.
[[nodiscard]] asset::MeshAssetData MakeTerrainTile(
    const asset::TerrainAssetData& Terrain,
    core::UVec2 Tile,
    std::string MaterialPath
);

// Whether a tile looks the same in both, which have the same header.
[[nodiscard]] bool IsSameTerrainTile(
    const asset::TerrainAssetData& Before,
    const asset::TerrainAssetData& After,
    core::UVec2 Tile
);

// How much of each layer lies where, one texel per corner.
[[nodiscard]] asset::TextureAssetData MakeTerrainWeightsTexture(const asset::TerrainAssetData& Terrain);

[[nodiscard]] asset::MaterialAssetData MakeTerrainMaterial(
    const landscape::TerrainComponent& Terrain,
    std::string WeightsTexturePath
);

}  // namespace plana::render_extract
