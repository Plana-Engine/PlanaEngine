#pragma once

#include <span>
#include <string>
#include <string_view>

namespace plana::cooker {

struct CookerCliOptions {
    std::string InputPath;
    std::string OutputCookedDir;
    std::string LogicalPrefix;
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
[[nodiscard]] int RunCookerCli(std::span<const std::string_view> Args);

}  // namespace plana::cooker
