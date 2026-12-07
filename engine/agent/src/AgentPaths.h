#pragma once

#include <string>
#include <string_view>

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

// Agent RPC file paths are untrusted: only logical paths inside a VFS mount resolve, never absolute, drive, UNC or
// CWD-relative physical paths. Each returns the physical path, or empty with OutError set.
[[nodiscard]] std::string ResolveAgentReadPath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath,
    std::string& OutError
);
[[nodiscard]] std::string ResolveAgentWritePath(
    const runtime::Runtime& Engine,
    std::string_view LogicalPath,
    std::string& OutError
);

}  // namespace plana::agent
