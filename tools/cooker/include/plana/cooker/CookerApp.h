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
    // .vmd input: the converted model (.gltf with extras.mmd) the motion is baked onto, and its cooked prefix.
    std::string ModelPath;
    std::string ModelPrefix;
    // --package: the game to package from the shipping build's bin folder given as --input (PackageGame).
    std::string PackageGame;
    bool GenerateLods = true;
    bool GenerateMipmaps = true;
    bool ForceRecook = false;
    bool CompressTextures = false;
    bool PrintJson = false;
    bool ShowHelp = false;
};

// --help gives options with ShowHelp set and stops reading; otherwise --input is required.
[[nodiscard]] core::Result<CookerCliOptions> ParseCookerArgs(std::span<const std::string_view> Args);
[[nodiscard]] std::string GetCookerUsageText();
[[nodiscard]] i32 RunCookerCli(std::span<const std::string_view> Args);

}  // namespace plana::cooker
