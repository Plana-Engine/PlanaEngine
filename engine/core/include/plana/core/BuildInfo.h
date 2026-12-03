#pragma once

#include <string_view>

namespace plana::core {

// Which source and build configuration this binary came from. Saved capture PNGs carry it so a screenshot can be
// reproduced on the same code (ARCHITECTURE 3.6, Capture Metadata).
struct BuildInfo {
    // Full git commit hash of the checkout at build time; "unknown" when git or the .git folder is unavailable.
    std::string_view Commit;
    // True when tracked files differed from Commit at build time (uncommitted edits).
    bool Dirty = false;
    // CMake build configuration: "Debug", "Release", "RelWithDebInfo", ...
    std::string_view Config;
};

[[nodiscard]] BuildInfo GetBuildInfo() noexcept;

}  // namespace plana::core
