#pragma once

#include <string>

namespace plana::platform {

struct BuildInfo {
    std::string Commit = "unknown";
    bool Dirty = false;
    std::string Config;
};

// Of the build that last finished this executable or the game code it loads (cmake/BuildRecord.cmake).
[[nodiscard]] BuildInfo GetBuildInfo();

}  // namespace plana::platform
