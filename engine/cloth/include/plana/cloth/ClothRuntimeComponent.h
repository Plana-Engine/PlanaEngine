#pragma once

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/physics/ClothSolver.h"
#include "plana/world/SkinningPalette.h"

namespace plana::cloth {

struct ClothWriteKey;

// The hanging cloth of a skinned mesh whose model has some.
struct ClothRuntimeComponent {
    using WriteKey = ClothWriteKey;
    using RuntimeOf = anim::SkinnedMeshComponent;

    physics::ClothState Simulation;
    core::WorldPosition64 EntityPosition{0.0, 0.0, 0.0};
    u32 TeleportSerial = 0;
    // The skeleton's joints, then one for each cloth vertex.
    world::SkinningPalette ShownMatrices;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The matrices that move the mesh drawn with the pose of PoseOwner.
template <typename SourceType>
[[nodiscard]] const world::SkinningPalette* FindShownPalette(
    const SourceType& Source,
    world::EntityId PoseOwner
) noexcept {
    const auto* const Cloth = Source.template TryGet<ClothRuntimeComponent>(PoseOwner);
    if (Cloth != nullptr && !Cloth->ShownMatrices.Get().empty()) {
        return &Cloth->ShownMatrices;
    }
    const auto* const Pose = Source.template TryGet<anim::SkinnedMeshRuntimeComponent>(PoseOwner);
    return Pose != nullptr ? &Pose->SkinningMatrices : nullptr;
}

}  // namespace plana::cloth
