#pragma once

#include <string>
#include <string_view>

#include "plana/asset/AssetManager.h"
#include "plana/core/Types.h"
#include "plana/landscape/LandscapeComponents.h"
#include "plana/render_extract/RenderExtract.h"

namespace plana::render_extract {

// Brings the meshes, the weights texture and the material up to date. TerrainName tells the entity's from others'.
// While another terrain loads, the last one stays.
void UpdateDrawnTerrain(
    asset::AssetManager& Assets,
    const std::string& Path,
    const landscape::TerrainComponent& Wanted,
    std::string_view TerrainName,
    bool WaitForAssets,
    DrawnTerrain& Drawn
);

}  // namespace plana::render_extract
