#include "plana/render/MeshLod.h"

#include <algorithm>

namespace plana::render {

f32 MeshLodDistance(const core::Vec3& CameraRelativeSphereCenter, f32 SphereRadius) {
    return std::max(0.0f, glm::length(CameraRelativeSphereCenter) - std::max(0.0f, SphereRadius));
}

u32 SelectMeshLod(f32 DistanceM, f32 LodBias, u32 LodCount) {
    if (LodCount <= 1u) {
        return 0u;
    }
    const f32 EffectiveDistance = DistanceM / std::max(0.1f, LodBias);
    u32 Lod = 0u;
    if (EffectiveDistance >= MeshLod3DistanceM) {
        Lod = 3u;
    } else if (EffectiveDistance >= MeshLod2DistanceM) {
        Lod = 2u;
    } else if (EffectiveDistance >= MeshLod1DistanceM) {
        Lod = 1u;
    }
    return std::min(Lod, LodCount - 1u);
}

}  // namespace plana::render
