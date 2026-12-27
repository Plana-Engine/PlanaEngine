#pragma once

#include <string_view>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"

namespace plana::asset {

// Each reader checks everything the engine later relies on (ranges, finite values, key order), so no other code repeats
// those checks.
[[nodiscard]] core::Result<MeshAssetData> ReadCookedMesh(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
);
[[nodiscard]] core::Result<TextureAssetData> ReadCookedTexture(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
);
[[nodiscard]] core::Result<MaterialAssetData> ReadCookedMaterial(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
);
[[nodiscard]] core::Result<SkeletonAssetData> ReadCookedSkeleton(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
);
[[nodiscard]] core::Result<AnimationAssetData> ReadCookedAnimation(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
);
[[nodiscard]] core::Result<TerrainAssetData> ReadCookedTerrain(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalKey,
    std::string_view CookedPath
);

}  // namespace plana::asset
