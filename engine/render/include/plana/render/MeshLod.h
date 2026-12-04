#pragma once

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

// Camera distances (meters, before LodBias) at which a mesh switches to LOD1, LOD2 and LOD3.
inline constexpr f32 MeshLod1DistanceM = 13.0f;
inline constexpr f32 MeshLod2DistanceM = 26.0f;
inline constexpr f32 MeshLod3DistanceM = 48.0f;

// Distance from the camera to the nearest point of a submesh's bounding sphere (0 inside it).
// Measured to the surface, not the centre: a large submesh such as a town's ground spans the camera's
// own position, and its centre can be 30 m away while the ground under the camera is 1 m away.
[[nodiscard]] f32 MeshLodDistance(const core::Vec3& CameraRelativeSphereCenter, f32 SphereRadius);

// LOD index in [0, LodCount - 1] for a camera distance; LodBias > 1 keeps finer LODs further out.
[[nodiscard]] u32 SelectMeshLod(f32 DistanceM, f32 LodBias, u32 LodCount);

}  // namespace plana::render
