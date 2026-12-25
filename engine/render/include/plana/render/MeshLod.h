#pragma once

#include <span>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/ViewShape.h"

namespace plana::render {

[[nodiscard]] f32 MeshLodDistance(const core::Vec3& CameraRelativeSphereCenter, f32 SphereRadius);

// How much of the world one pixel of a view covers at a distance.
[[nodiscard]] f32 PixelSizeM(const ViewShape& Shape, f32 ViewHeightPixels, f32 DistanceM);

// The coarsest level that strays from the full mesh by no more than the allowed error. Levels run from fine to coarse.
[[nodiscard]] u32 SelectMeshLod(std::span<const GpuLodDrawRange> Levels, f32 AllowedErrorM);

}  // namespace plana::render
