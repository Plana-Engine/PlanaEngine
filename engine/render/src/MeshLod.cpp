#include "plana/render/MeshLod.h"

#include <algorithm>

namespace plana::render {

f32 MeshLodDistance(const core::Vec3& CameraRelativeSphereCenter, f32 SphereRadius) {
    return std::max(0.0f, glm::length(CameraRelativeSphereCenter) - std::max(0.0f, SphereRadius));
}

f32 PixelSizeM(const ViewShape& Shape, f32 ViewHeightPixels, f32 DistanceM) {
    return 2.0f * (Shape.HalfOffset.y + Shape.HalfSlope.y * DistanceM) / std::max(1.0f, ViewHeightPixels);
}

u32 SelectMeshLod(std::span<const GpuLodDrawRange> Levels, f32 AllowedErrorM) {
    u32 Lod = 0u;
    while (Lod + 1u < Levels.size() && Levels[Lod + 1u].SimplifyErrorM <= AllowedErrorM) {
        ++Lod;
    }
    return Lod;
}

}  // namespace plana::render
