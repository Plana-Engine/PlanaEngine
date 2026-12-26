#pragma once

#include <span>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct CookerCliOptions {
    std::string InputPath;
    std::string OutputCookedDirectory;
    std::string LogicalPrefix;
    std::string StampPath;
    std::string ModelPath;
    std::string ModelPrefix;
    std::string PackageGame;
    std::string GameSourceDirectory;
    std::string CheckedGame;
    std::string CheckedEngine;
    bool GenerateLods = true;
    bool GenerateMipmaps = true;
    bool ForceRecook = false;
    bool CompressTextures = false;
    bool PrintJson = false;
    bool ListTextures = false;
    bool ListLevelFiles = false;
    bool ShowHelp = false;
};

[[nodiscard]] core::Result<CookerCliOptions> ParseCookerArgs(std::span<const std::string_view> Args);
[[nodiscard]] std::string GetCookerUsageText();
[[nodiscard]] i32 RunCookerCli(std::span<const std::string_view> Args);

}  // namespace plana::cooker
