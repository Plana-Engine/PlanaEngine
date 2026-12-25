#pragma once

#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

// Every Url is https. The calls block; redirects are followed.

[[nodiscard]] core::Result<std::string> FetchUrlText(std::string_view Url, const std::stop_token& Stop = {});

// How many bytes DownloadUrl will bring, without bringing them.
[[nodiscard]] core::Result<u64> FetchUrlSize(std::string_view Url);

// Appends what Destination lacks of the file at Url. OnBytes gets the size of each piece as it arrives.
// ErrorCode::Cancelled when Stop is requested, leaving the partial file to continue from.
[[nodiscard]] core::Result<void> DownloadUrl(
    std::string_view Url,
    const std::filesystem::path& Destination,
    const std::function<void(u64)>& OnBytes,
    const std::stop_token& Stop = {}
);

}  // namespace plana::platform
