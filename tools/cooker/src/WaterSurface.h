#pragma once

#include "plana/asset/WaterFlowMap.h"
#include "plana/cooker/GltfCooker.h"

namespace plana::cooker {

// Fills in the foam of a settled river: white where the water loses energy in jumps and against rocks, then thinner
// along the flow as the bubbles burst.
void SpreadFoam(asset::WaterFlowMap& Map);

// The mesh the river is drawn with. Uv0 is the ground plane in meters, Uv1 the velocity in m/s along +X and +Z, blue of
// the vertex color the foam. It reaches a little into the banks, where the terrain hides its edge.
[[nodiscard]] RawMeshCookInput MakeWaterSurfaceMesh(const asset::WaterFlowMap& Map);

}  // namespace plana::cooker
