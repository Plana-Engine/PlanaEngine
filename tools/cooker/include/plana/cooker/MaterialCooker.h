#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct MaterialCookOptions {
    bool ForceRecook = false;
    // Logical asset key written to asset_manifest.json (must start with engine:// or game://).
    // Empty defaults to "engine://materials/<file name>".
    std::string LogicalKey;
};

struct MaterialCookSummary {
    std::string LogicalKey;
    std::string CookedRelativePath;
    std::string ManifestPath;
    std::string CustomShaderPath;
    std::vector<std::string> ParentFiles;
    bool SkippedUpToDate = false;
};

[[nodiscard]] bool IsMaterialInstanceFileName(std::string_view FileName) noexcept;

[[nodiscard]] core::Result<MaterialCookSummary> CookMaterialFile(
    std::string_view InputMaterialPath,
    std::string_view OutputCookedDirectory,
    const MaterialCookOptions& Options = {}
);

}  // namespace plana::cooker
