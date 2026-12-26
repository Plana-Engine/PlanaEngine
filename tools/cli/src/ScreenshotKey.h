#pragma once

#include <optional>
#include <string>

#include "plana/core/Result.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::cli {

// What to tell the person, or nothing when the key was not pressed.
[[nodiscard]] std::optional<core::Result<std::string>> SaveScreenshotOnKeyPress(runtime::Runtime& Engine);

}  // namespace plana::cli
