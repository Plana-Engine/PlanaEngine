#pragma once

// Helpers shared by the cookers (glTF, audio, VMD motion): content-addressed .passet files and the
// asset_manifest.json they are listed in, plus the small path / name rules every cooker uses.

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

using core::ToLowerAscii;
using platform::PathToUtf8;
using platform::Utf8ToPath;
using platform::WriteFileAtomic;

[[nodiscard]] bool HasContentRoot(std::string_view Key) noexcept;

[[nodiscard]] std::string MissingContentRootError(std::string_view Key);

// Logical key prefix of a cooked model: Requested with trailing '/' removed, or "engine://models/<file stem>" when
// Requested is empty. The glTF cooker names the model's assets with it and the VMD cooker
// finds the model's meshes with it, so both must resolve it the same way.
[[nodiscard]] std::string ResolveModelPrefix(std::string_view Requested, const std::filesystem::path& ModelPath);

// Logical key of the cooked mesh made from glTF mesh MeshIndex: "<prefix>/mesh_<n>".
[[nodiscard]] std::string CookedMeshKey(std::string_view ModelPrefix, usize MeshIndex);

[[nodiscard]] std::string CookedFileName(const core::Uuid& ContentHash);

enum class CookedFileWrite : u8 {
    Written,
    SkippedUpToDate,  // a file of the same size is already there and Force is off
};

[[nodiscard]] core::Result<CookedFileWrite> WriteCookedFile(
    const std::filesystem::path& OutputDirectory,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
);

[[nodiscard]] std::filesystem::path ManifestPathIn(const std::filesystem::path& OutputDirectory);

[[nodiscard]] core::Json LoadManifest(const std::filesystem::path& ManifestFile);

[[nodiscard]] core::Json ManifestAssetEntry(const core::Uuid& ContentHash, asset::AssetKind Kind);

// Writes the manifest as canonical JSON (atomic).
[[nodiscard]] core::Result<void> WriteManifest(const std::filesystem::path& ManifestFile, const core::Json& Manifest);

struct CookedFile {
    bool SkippedUpToDate = false;
    std::string CookedRelativePath;
    std::string ManifestPath;
};

[[nodiscard]] core::Result<CookedFile> WriteCookedAsset(
    const std::filesystem::path& OutputDirectory,
    std::string_view LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
);

}  // namespace plana::cooker
