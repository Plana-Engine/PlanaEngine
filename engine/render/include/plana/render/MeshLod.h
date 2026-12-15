#pragma once

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

inline constexpr f32 MeshLod1DistanceM = 13.0f;
inline constexpr f32 MeshLod2DistanceM = 26.0f;
inline constexpr f32 MeshLod3DistanceM = 48.0f;

[[nodiscard]] f32 MeshLodDistance(const core::Vec3& CameraRelativeSphereCenter, f32 SphereRadius);

[[nodiscard]] u32 SelectMeshLod(f32 DistanceM, f32 LodBias, u32 LodCount);

}  // namespace plana::render
