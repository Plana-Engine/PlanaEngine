#pragma once

// Plain-file helpers shared by the VFS, the file watcher and the offline tools (cooker): UTF-8 <-> std::filesystem
// path conversion and atomic writes.

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

// UTF-8 text to a path (std::filesystem would read a plain char string in the system code page on Windows).
[[nodiscard]] std::filesystem::path Utf8ToPath(std::string_view Utf8);
// Path to UTF-8 text with '/' separators.
[[nodiscard]] std::string PathToUtf8(const std::filesystem::path& Path);

// Writes through a temporary file next to TargetPath and a rename, so readers never see a partial file. Creates the
// parent folders. The error (IoFailed) says which step failed; the temporary file is removed then.
[[nodiscard]] core::Result<void> WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes);

}  // namespace plana::platform
