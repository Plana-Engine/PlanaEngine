#pragma once

#include <memory>
#include <span>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::physics {

// A capsule on a joint that the cloth cannot enter.
struct ClothCollider {
    u32 Joint = 0;
    core::Vec3 StartM{0.0f, 0.0f, 0.0f};
    core::Vec3 EndM{0.0f, 0.0f, 0.0f};
    f32 StartRadiusM = 0.0f;
    f32 EndRadiusM = 0.0f;
};

// Everything that one cloth carries from tick to tick. Its axes are the world's, around the entity.
struct ClothState {
    std::vector<core::Vec3> PositionsM;
    std::vector<core::Vec3> VelocitiesMps;
    std::vector<core::Mat4> HeldBy;  // the skinning matrices of the last tick
    core::Quat EntityRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct ClothStepInput {
    f32 DeltaSec = 0.0f;
    core::Quat EntityRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityMoveM{0.0f, 0.0f, 0.0f};  // since the last tick
    core::Vec3 GravityMps2{0.0f, -9.81f, 0.0f};
    core::Vec3 WindMps{0.0f, 0.0f, 0.0f};
    f32 AirDragPerSec = 3.0f;
    // How far the cloth may leave the place where the bones hold it, against the usual.
    f32 FreedomScale = 1.0f;
    std::span<const core::Mat4> ModelMatrices;
    std::span<const core::Mat4> SkinningMatrices;
};

// Writes the matrix of each cloth vertex when nothing but the bones moves it.
void FollowBones(
    const asset::ClothAssetData& Cloth,
    std::span<const core::Mat4> SkinningMatrices,
    std::span<core::Mat4> OutClothMatrices
);

// Simulates the cloth of one model. Characters of the model share it, and several threads may step at once.
class ClothSolver {
public:
    ClothSolver(asset::SkeletonAssetPtr InSkeleton, std::vector<ClothCollider> InColliders);
    ~ClothSolver();
    ClothSolver(const ClothSolver&) = delete;
    ClothSolver& operator=(const ClothSolver&) = delete;

    // An empty state starts where the bones hold the cloth.
    void Step(const ClothStepInput& Input, ClothState& InOutState, std::span<core::Mat4> OutClothMatrices) const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::physics
