#pragma once

#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "plana/core/Result.h"

namespace plana::cooker {

struct GameFolders {
    std::filesystem::path EngineContent;  // of the build, with cooked/ in it
    std::filesystem::path GameContent;  // of the build, with cooked/ in it
    std::filesystem::path GameSource;  // games/<name> of the checkout: its C++ names assets too
};

struct UsedEngineAssets {
    std::set<std::string> CookedPaths;  // as in the asset manifest: "cooked/<hash>.passet"
    // Names in C++ that are only the start of asset names, such as "engine://models/": code puts the rest behind them,
    // so every asset that starts with one counts as used.
    std::vector<std::string> NameStarts;
};

// The cooked engine assets a game can load: those that its content and C++ name ("engine://..."), those that the named
// files and assets name in turn, and those that engine code loads by itself.
[[nodiscard]] core::Result<UsedEngineAssets> FindUsedEngineAssets(const GameFolders& Folders);

}  // namespace plana::cooker
