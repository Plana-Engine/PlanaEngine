#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"

namespace plana::asset {

struct AssetManifest {
    std::unordered_map<std::string, std::string> CookedPathByKey;
    std::unordered_map<std::string, CookedModelEntry> ModelsByKey;
};

// The key itself when it names its content root. Otherwise empty, with one logged error per key.
[[nodiscard]] std::string_view CheckAssetKey(std::string_view Key);

[[nodiscard]] core::Result<AssetManifest> ReadAssetManifest(
    const platform::VirtualFileSystem& Vfs,
    std::string_view ManifestLogicalPath
);

}  // namespace plana::asset
