#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::agent {

// The model file a cooked model key comes from: "<Model>.<ext>", or "<Model>/<name>.<ext>" when it has its own folder.
[[nodiscard]] std::optional<std::string> FindModelSourceFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view Model
);

// The .cook.json that says how that model file is cooked.
[[nodiscard]] std::string CookSidecarPath(std::string_view ModelSourceFile);

// An empty object when the file does not exist.
[[nodiscard]] core::Result<core::Json> ReadJsonObjectFile(
    const platform::VirtualFileSystem& Vfs,
    const std::string& File
);

}  // namespace plana::agent
