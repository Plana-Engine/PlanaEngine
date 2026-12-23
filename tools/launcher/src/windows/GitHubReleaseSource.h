#pragma once

#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/launcher/ReleaseManifest.h"
#include "plana/launcher/ReleaseSource.h"

namespace plana::launcher {

// The releases of this repository (.github/workflows/publish_release.yml). Nobody signs in.
class GitHubReleaseSource final : public IReleaseSource {
public:
    core::Result<std::string> FetchLatestManifest() override;
    core::Result<void> Download(
        const ReleaseAsset& Asset,
        const std::filesystem::path& Destination,
        const std::function<void(u64)>& OnBytes,
        const std::stop_token& Stop
    ) override;
};

}  // namespace plana::launcher
