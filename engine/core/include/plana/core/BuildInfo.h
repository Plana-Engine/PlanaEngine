#pragma once

#include <string_view>

namespace plana::core {

struct BuildInfo {
    std::string_view Commit;
    bool Dirty = false;
    std::string_view Config;
};

[[nodiscard]] BuildInfo GetBuildInfo() noexcept;

}  // namespace plana::core
