#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/physics/ClothSolver.h"

namespace plana::cloth {

struct ClothWriteKey;

// The hanging cloth of a skinned mesh whose model has some.
struct ClothRuntimeComponent {
    using WriteKey = ClothWriteKey;
    using RuntimeOf = anim::SkinnedMeshComponent;

    physics::ClothState Simulation;
    core::WorldPosition64 EntityPosition{0.0, 0.0, 0.0};
    u32 TeleportSerial = 0;
    // One for each cloth vertex. The drawn mesh takes them as joints after the skeleton's own.
    std::vector<core::Mat4> Matrices;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

template <typename SourceType>
[[nodiscard]] std::span<const core::Mat4> FindClothMatrices(const SourceType& Source, world::EntityId Entity) noexcept {
    const auto* const Cloth = Source.template TryGet<ClothRuntimeComponent>(anim::FindPoseOwner(Source, Entity));
    return Cloth != nullptr ? std::span<const core::Mat4>(Cloth->Matrices) : std::span<const core::Mat4>{};
}

}  // namespace plana::cloth
