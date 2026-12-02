#pragma once

// File helpers shared by the single-file cookers (audio, VMD motion): UTF-8 paths, atomic writes, and merging one
// entry into the asset_manifest.json the glTF cooker writes.

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

[[nodiscard]] std::filesystem::path Utf8ToPath(std::string_view Utf8);
[[nodiscard]] std::string PathToUtf8(const std::filesystem::path& Path);

// Writes through a temporary file and a rename, so readers never see a partial file.
[[nodiscard]] bool WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes);

struct CookedFileResult {
    bool Success = false;
    bool SkippedUpToDate = false;
    std::string CookedRelativePath;
    std::string ManifestPath;
    std::string ErrorMessage;
};

// Writes OutputDir/<content hash>.passet (skipped when an identical-size file is there and Force is off) and merges
// {"cooked_path", "content_hash", "kind"} under LogicalKey into OutputDir/asset_manifest.json.
[[nodiscard]] CookedFileResult WriteCookedAsset(
    const std::filesystem::path& OutputDir,
    std::string_view LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
);

}  // namespace plana::cooker
