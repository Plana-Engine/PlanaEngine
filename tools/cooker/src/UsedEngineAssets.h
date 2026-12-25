#pragma once

#include <filesystem>
#include <set>
#include <string>

#include "plana/core/Result.h"

namespace plana::cooker {

struct GameFolders {
    std::filesystem::path EngineContent;  // with cooked/ in it
    std::filesystem::path GameContent;  // of the build, with cooked/ in it
    std::filesystem::path GameSource;  // games/<name> of the checkout: its C++ names assets too
};

// Fails when packaging could miss an engine asset the game loads: its data or C++ names one ("engine://...") that does
// not exist, which is also how the start of a name put together at run time shows ("engine://models/" + Name), or its
// C++ holds a name in a plain string instead of a path type.
[[nodiscard]] core::Result<void> CheckEngineNames(const GameFolders& Folders);

// Fails when engine C++ names a cooked engine asset outside plana/core/EngineAssets.h: packages would miss it.
[[nodiscard]] core::Result<void> CheckEngineCode(
    const std::filesystem::path& EngineContentFolder,
    const std::filesystem::path& EngineSource
);

// The cooked files ("cooked/<hash>.passet", as in the asset manifest) of the engine assets a game can load: those that
// its content and C++ name, those that the named files and assets name in turn, and core::EngineCodeAssets. Fails like
// CheckEngineNames.
[[nodiscard]] core::Result<std::set<std::string>> FindUsedEngineAssets(const GameFolders& Folders);

}  // namespace plana::cooker
