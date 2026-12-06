#pragma once

#include <span>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::cooker {

struct CookerCliOptions {
    std::string InputPath;
    std::string OutputCookedDirectory;
    std::string LogicalPrefix;
    // .vmd input: the converted model (.gltf with extras.mmd) the motion is baked onto, and its cooked prefix.
    std::string ModelPath;
    std::string ModelPrefix;
    bool GenerateLods = true;
    bool GenerateMipmaps = true;
    bool ForceRecook = false;
    bool PrintJson = false;
    bool ShowHelp = false;
};

struct CookerParseResult {
    bool Ok = true;
    CookerCliOptions Options{};
    std::string ErrorMessage;
};

[[nodiscard]] CookerParseResult ParseCookerArgs(std::span<const std::string_view> Args);
[[nodiscard]] std::string GetCookerUsageText();
[[nodiscard]] i32 RunCookerCli(std::span<const std::string_view> Args);

}  // namespace plana::cooker
