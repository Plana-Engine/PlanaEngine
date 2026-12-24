#pragma once

#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/launcher/ReleaseManifest.h"

namespace plana::launcher {

// Where releases come from: GitHub in the launcher, a folder in tests. Called on the session's worker thread.
class IReleaseSource {
public:
    IReleaseSource() = default;
    IReleaseSource(const IReleaseSource&) = delete;
    IReleaseSource& operator=(const IReleaseSource&) = delete;
    virtual ~IReleaseSource() = default;

    // The text of the newest release's manifest.json, once its signature proves that we made it.
    // Returns ErrorCode::NotFound when the releases cannot be reached and ErrorCode::Unsupported without that proof.
    [[nodiscard]] virtual core::Result<std::string> FetchLatestManifest() = 0;

    // Appends what Destination lacks of Asset. OnBytes gets the size of each piece as it arrives.
    // Returns ErrorCode::Cancelled when Stop is requested, leaving the partial file to continue from.
    [[nodiscard]] virtual core::Result<void> Download(
        const ReleaseAsset& Asset,
        const std::filesystem::path& Destination,
        const std::function<void(u64)>& OnBytes,
        const std::stop_token& Stop
    ) = 0;
};

}  // namespace plana::launcher
