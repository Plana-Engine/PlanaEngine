#pragma once

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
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

inline constexpr std::array<std::string_view, 4> ModelExtensions{".gltf", ".glb", ".vrm", ".fbx"};

[[nodiscard]] bool HasContentRoot(std::string_view Key) noexcept;

[[nodiscard]] std::string MissingContentRootError(std::string_view Key);

// Logical key prefix of a cooked model: Requested with trailing '/' removed, or "engine://models/<file name>" when
// Requested is empty. The glTF cooker names the model's assets with it and the VMD cooker
// finds the model's meshes with it, so both must resolve it the same way.
[[nodiscard]] std::string ResolveModelPrefix(std::string_view Requested, const std::filesystem::path& ModelPath);

// <file>.cook.json beside a model or an image: what its cook needs that the file does not say.
[[nodiscard]] std::filesystem::path SidecarPathOf(std::filesystem::path Source);

// Nothing when Source has no sidecar. Fails when a sidecar in its folder is named after no file, since no cook reads
// it.
[[nodiscard]] core::Result<std::optional<std::string>> ReadSidecarOf(const std::filesystem::path& Source);

[[nodiscard]] std::string CookedMeshKey(std::string_view ModelPrefix, usize MeshIndex);

[[nodiscard]] std::string CookedFileName(const core::Uuid& ContentHash);

enum class CookedFileWrite : u8 {
    Written,
    SkippedUpToDate,  // a file of the same size is already there and Force is off
};

// The caller lists the file in the manifest within MinUnlistedAge, or it is removed again.
[[nodiscard]] core::Result<CookedFileWrite> WriteCookedFile(
    const std::filesystem::path& OutputDirectory,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
);

[[nodiscard]] std::filesystem::path ManifestPathIn(const std::filesystem::path& OutputDirectory);

[[nodiscard]] core::Result<core::Json> LoadManifest(const std::filesystem::path& ManifestFile);

[[nodiscard]] core::Json ManifestAssetEntry(const core::Uuid& ContentHash, asset::AssetKind Kind);

// "cooked/<file>" of an entry in the manifest's "Assets".
[[nodiscard]] std::string CookedPathOf(const core::Json& ManifestAsset);

[[nodiscard]] std::set<std::string> ListCookedPaths(const core::Json& Manifest);

// Held by the one process that changes the manifest of OutputDirectory or removes files there.
[[nodiscard]] std::filesystem::path ManifestLockFile(const std::filesystem::path& OutputDirectory);

// How long a cooked file stays after the manifest stopped listing it: a running engine may still read it, and a cook
// writes its files before it lists them.
inline constexpr std::chrono::hours MinUnlistedAge{1};

// The only way to change the manifest: reads it, applies Change and writes it while no other cooker process can. Once
// in MinUnlistedAge it also removes the cooked files that the manifest has not listed for that long.
[[nodiscard]] core::Result<void> UpdateManifest(
    const std::filesystem::path& OutputDirectory,
    const std::function<void(core::Json& Manifest)>& Change
);

// What a build system reads after a cook: the empty file Stamp, and <Stamp>.d, a Makefile rule that names the files the
// cook read.
[[nodiscard]] core::Result<void> WriteCookStamp(
    const std::filesystem::path& Stamp,
    std::span<const std::string> SourceFiles
);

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

// The cooked file already made from this source, for cooks too slow to repeat only to find the same bytes.
[[nodiscard]] std::optional<std::string> FindCookedPathMadeFrom(
    const std::filesystem::path& OutputDirectory,
    std::string_view Key,
    asset::AssetKind Kind,
    const core::Uuid& SourceHash
);

}  // namespace plana::cooker
