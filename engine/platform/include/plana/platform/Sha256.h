#pragma once

#include <filesystem>
#include <span>
#include <string>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

// Lowercase hex.
[[nodiscard]] std::string Sha256Hex(std::span<const u8> Bytes);
[[nodiscard]] core::Result<std::string> Sha256HexOfFile(const std::filesystem::path& Path);

}  // namespace plana::platform
