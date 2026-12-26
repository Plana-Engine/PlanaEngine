#pragma once

#include <span>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// A skinned mesh of the model, all in the skeleton's bind pose.
struct ClothSourceMesh {
    std::span<const asset::PbrStaticVertex> Vertices;
    std::span<const u32> Indices;
    std::span<asset::SkinnedVertexBinary> Skin;
};

// Finds the cloth that hangs around the body: a surface that three or more spring bone strands move, like a
// skirt or a coat. The vertices on it, and on the pockets, linings and trims beside it, then follow the cloth's
// vertices in place of the bones. Empty when the model has no such cloth.
[[nodiscard]] asset::ClothAssetData CookCloth(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar,
    std::span<const ClothSourceMesh> Meshes
);

struct ClothBinding {
    f32 DistanceM = 0.0f;
    asset::SkinnedVertexBinary Skin{};
};

// Binds a place of the bind pose to the nearest triangle of the cloth.
[[nodiscard]] ClothBinding BindToCloth(
    const asset::ClothAssetData& Cloth,
    const core::Vec3& PlaceM,
    u32 FirstClothJoint
);

// Splits the triangles that follow the cloth into smaller flat ones, so that they bend with its folds.
void SplitAlongCloth(const asset::ClothAssetData& Cloth, u32 FirstClothJoint, RawMeshCookInput& InOutMesh);

}  // namespace plana::cooker
