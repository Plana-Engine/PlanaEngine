#pragma once

#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::render {

[[nodiscard]] core::Result<u32> CookShaders(std::string_view OutDirectory, const std::string& ShaderDirectory = {});

}  // namespace plana::render
