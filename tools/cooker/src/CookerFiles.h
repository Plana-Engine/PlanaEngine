#pragma once

// Helpers shared by the cookers (glTF, audio, VMD motion): content-addressed .passet files and the
// asset_manifest.json they are listed in, plus the small path / name rules every cooker uses.

#include <filesystem>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

using core::ToLowerAscii;
using platform::PathToUtf8;
using platform::Utf8ToPath;
using platform::WriteFileAtomic;

// True when Key names its content root ("engine://..." or "game://..."). Every cooked asset key does; the cookers
// refuse any other prefix or key.
[[nodiscard]] bool HasContentRoot(std::string_view Key) noexcept;

// The error for a --prefix / logical key that does not name its content root.
[[nodiscard]] std::string MissingContentRootError(std::string_view Key);

// Logical key prefix of a cooked model: Requested with trailing '/' removed, or "engine://models/<file stem>" when
// Requested is empty. The glTF cooker names the model's assets with it and the VMD cooker
// finds the model's meshes with it, so both must resolve it the same way.
[[nodiscard]] std::string ResolveModelPrefix(std::string_view Requested, const std::filesystem::path& ModelPath);

// Logical key of the cooked mesh made from glTF mesh MeshIndex: "<prefix>/mesh_<n>".
[[nodiscard]] std::string CookedMeshKey(std::string_view ModelPrefix, usize MeshIndex);

// "<content hash>.passet": the file name of a cooked container in the output folder.
[[nodiscard]] std::string CookedFileName(const core::Uuid& ContentHash);

enum class CookedFileWrite : u8 {
    Written,
    SkippedUpToDate,  // a file of the same size is already there and Force is off
    Failed,
};

// Writes ContainerBytes to OutputDirectory/CookedFileName(ContentHash).
[[nodiscard]] CookedFileWrite WriteCookedFile(
    const std::filesystem::path& OutputDirectory,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
);

// OutputDirectory/asset_manifest.json.
[[nodiscard]] std::filesystem::path ManifestPathIn(const std::filesystem::path& OutputDirectory);

// The manifest at ManifestFile ({"schema_version", "assets", "models"}), keeping the existing "assets" and "models"
// entries. An empty manifest when the file is missing or unreadable.
[[nodiscard]] nlohmann::json LoadManifest(const std::filesystem::path& ManifestFile);

// One "assets" entry: {"cooked_path", "content_hash", "kind"}.
[[nodiscard]] nlohmann::json ManifestAssetEntry(const core::Uuid& ContentHash, asset::AssetKind Kind);

// Writes the manifest as canonical JSON (atomic).
[[nodiscard]] bool WriteManifest(const std::filesystem::path& ManifestFile, const nlohmann::json& Manifest);

struct CookedFileResult {
    bool Success = false;
    bool SkippedUpToDate = false;
    std::string CookedRelativePath;
    std::string ManifestPath;
    std::string ErrorMessage;
};

// Single-file cookers (audio, VMD): writes the .passet and merges its entry under LogicalKey into the manifest.
[[nodiscard]] CookedFileResult WriteCookedAsset(
    const std::filesystem::path& OutputDirectory,
    std::string_view LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
);

}  // namespace plana::cooker
