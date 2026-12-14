#pragma once

#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::render {

// Compiles every shader the renderer uses (ray-query ones included) into OutDirectory, one SPIR-V file per shader,
// which a PLANA_SHIPPING build reads from '<executable dir>/shaders/cooked/' instead of compiling Slang
// (`plana --cook-shaders <folder>`). ShaderDirectory: the Slang sources; empty finds the engine's own. Returns the
// number of files written. Development builds only: shipping builds have no shader compiler to link.
[[nodiscard]] core::Result<u32> CookShaders(std::string_view OutDirectory, const std::string& ShaderDirectory = {});

}  // namespace plana::render
