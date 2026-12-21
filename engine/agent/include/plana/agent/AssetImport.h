#pragma once

// What asset_import takes: the kinds of source file it brings into a game's content, the folders each kind may go to,
// and the target it picks when none is given. The Editor's Import dialog fills itself from these.

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::agent {

enum class AssetImportKind : u8 {
    // glTF, GLB or VRM: cooked, and given a prefab to place it.
    Model,
    // PNG, JPG or TGA: cooked into a texture.
    Image,
    // WAV, MP3 or FLAC: cooked into an Opus stream, under the key of its own path (what sound cues name).
    Sound,
};

// The kind of a source file by its extension (".glb", any case); nothing when asset_import does not take it.
[[nodiscard]] std::optional<AssetImportKind> FindAssetImportKind(std::string_view Extension);
// Why a source file is not taken and what to do instead, for an extension FindAssetImportKind refuses.
[[nodiscard]] std::string ExplainRefusedImport(std::string_view Extension);
// Every extension asset_import takes, without dots, ';'-separated ("gltf;glb;..."): the open-file dialog's filter.
[[nodiscard]] std::string_view ListAssetImportExtensions() noexcept;
// The game content folders a kind may go to; the first is where it goes by default.
[[nodiscard]] std::span<const std::string_view> ListAssetImportFolders(AssetImportKind Kind) noexcept;
// "game://<default folder>/<file name in lower case, other characters as '_', without extension>".
[[nodiscard]] std::string MakeDefaultImportTarget(std::string_view SourcePath, AssetImportKind Kind);
[[nodiscard]] std::string_view AssetImportKindName(AssetImportKind Kind) noexcept;

}  // namespace plana::agent
