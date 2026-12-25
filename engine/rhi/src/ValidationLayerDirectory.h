#pragma once

namespace plana::rhi {

// The folder of the Vulkan validation layer that vcpkg installed for this build; nullptr when it installed none. A
// source file of its own, because an absolute path in a compile keeps its object from being shared between worktrees
// (cmake/CompilerCache.cmake).
[[nodiscard]] const char* FindInstalledValidationLayerDirectory();

}  // namespace plana::rhi
