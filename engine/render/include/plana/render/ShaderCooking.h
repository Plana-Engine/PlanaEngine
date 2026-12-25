#pragma once

#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::render {

// Writes the SPIR-V of the renderer's shaders and of the custom surface shaders in engine:// and game://, by the names
// a shipping build looks them up. Returns how many files it wrote.
[[nodiscard]] core::Result<u32> CookShaders(std::string_view OutDirectory, const platform::VirtualFileSystem& Files);

}  // namespace plana::render
