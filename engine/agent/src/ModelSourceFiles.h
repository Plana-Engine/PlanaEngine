#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::agent {

// The .cook.json that says how that model file is cooked.
[[nodiscard]] std::string CookSidecarPath(std::string_view ModelSourceFile);

// An empty object when the file does not exist.
[[nodiscard]] core::Result<core::Json> ReadJsonObjectFile(
    const platform::VirtualFileSystem& Vfs,
    const std::string& File
);

}  // namespace plana::agent
