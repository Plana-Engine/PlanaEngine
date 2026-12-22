#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::agent {

enum class AssetImportKind : u8 {
    Model,
    Image,
    Sound,
};

[[nodiscard]] std::optional<AssetImportKind> FindAssetImportKind(std::string_view Extension);
[[nodiscard]] std::string ExplainRefusedImport(std::string_view Extension);
[[nodiscard]] std::string_view ListAssetImportExtensions() noexcept;
[[nodiscard]] std::span<const std::string_view> ListAssetImportFolders(AssetImportKind Kind) noexcept;
[[nodiscard]] std::string MakeDefaultImportTarget(std::string_view SourcePath, AssetImportKind Kind);
[[nodiscard]] std::string_view AssetImportKindName(AssetImportKind Kind) noexcept;

}  // namespace plana::agent
