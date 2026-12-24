#pragma once

#include <string_view>

namespace plana::render {

// The .slang files in the checkout this engine was built in. A source file of its own, because an absolute path in a
// compile keeps its object from being shared between worktrees (cmake/CompilerCache.cmake).
[[nodiscard]] std::string_view GetShaderSourceDirectory();

}  // namespace plana::render
