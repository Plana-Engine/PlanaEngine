#pragma once

#include <string>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::asset {

// The triangles of the finest level.
struct MeshGeometry {
    std::vector<MeshLease> Leases;
    std::vector<core::Vec3> Positions;
    std::vector<u32> Indices;
};

// The path names a built-in shape, a mesh or a whole model, like Mesh.mesh_asset_path; only a built-in shape works
// without Assets. Loads what is not loaded yet. Without positions when it could not be loaded.
[[nodiscard]] MeshGeometry LoadMeshGeometry(AssetManager* Assets, const std::string& MeshAssetPath);

}  // namespace plana::asset
