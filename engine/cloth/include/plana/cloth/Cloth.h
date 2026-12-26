#pragma once

#include <map>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/physics/ClothSolver.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/World.h"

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

// The solvers of the models that wear cloth now.
struct ClothSolvers {
    static constexpr std::string_view ServiceName = "ClothSolvers";
    static constexpr bool OutsideSimulation = true;

    struct Entry {
        asset::HumanoidAvatarPtr Avatar;
        std::shared_ptr<const physics::ClothSolver> Solver;
    };
    std::map<asset::SkeletonAssetPtr, Entry> OfSkeleton;
};

void RegisterClothTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddClothSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    ClothSolvers& Solvers
);

}  // namespace plana::cloth
