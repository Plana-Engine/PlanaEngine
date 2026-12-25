#pragma once

#include <filesystem>
#include <stop_token>

#include "plana/core/Result.h"

namespace plana::platform {

// Unpacks a .tar.gz, or on Windows also a .zip, into Folder, which is emptied first. Blocks until it is done.
// ErrorCode::Cancelled when Stop is requested, leaving what was unpacked by then.
[[nodiscard]] core::Result<void> UnpackArchive(
    const std::filesystem::path& Archive,
    const std::filesystem::path& Folder,
    const std::stop_token& Stop = {}
);

}  // namespace plana::platform
