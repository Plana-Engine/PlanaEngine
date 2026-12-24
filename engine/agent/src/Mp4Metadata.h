#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "plana/core/Result.h"

namespace plana::agent {

// Capture metadata of a video: the counterpart of the plana_capture text chunk of a PNG. It is a `uuid` box after the
// last one, which players skip. scripts/capture/capture_info.py reads it too.
[[nodiscard]] core::Result<void> AppendMp4CaptureMetadata(const std::filesystem::path& File, std::string_view Text);
[[nodiscard]] core::Result<std::string> ReadMp4CaptureMetadata(const std::filesystem::path& File);

}  // namespace plana::agent
