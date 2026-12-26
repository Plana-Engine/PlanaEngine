#pragma once

#include <map>
#include <memory>
#include <string_view>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Result.h"
#include "plana/physics/ClothSolver.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/World.h"

namespace plana::cloth {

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
