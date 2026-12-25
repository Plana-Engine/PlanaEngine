#include "GitHubReleaseSource.h"

#include <format>
#include <string_view>
#include <system_error>

#include "plana/launcher/ReleaseSignature.h"
#include "plana/platform/HttpDownload.h"

namespace plana::launcher {

namespace {

// GitHub answers with a redirect to its file host.
constexpr std::string_view ReleasesUrl = "https://github.com/Plana-Engine/PlanaEngine/releases";

}  // namespace

core::Result<std::string> GitHubReleaseSource::FetchLatestManifest() {
    const std::string Url = std::format("{}/latest/download/manifest.json", ReleasesUrl);
    core::Result<std::string> Manifest = platform::FetchUrlText(Url);
    if (!Manifest) {
        return Manifest;
    }
    const core::Result<std::string> Signature = platform::FetchUrlText(Url + ".sig");
    if (!Signature) {
        return core::Fail(Signature.error());
    }
    if (!IsSignatureValid(*Manifest, *Signature, PLANA_RELEASE_PUBLIC_KEY)) {
        return core::Fail(core::ErrorCode::Unsupported, "the newest release is not signed with our key");
    }
    return Manifest;
}

core::Result<void> GitHubReleaseSource::Download(
    const ReleaseAsset& Asset,
    const std::filesystem::path& Destination,
    const std::function<void(u64)>& OnBytes,
    const std::stop_token& Stop
) {
    std::error_code Error;
    const u64 Present = std::filesystem::file_size(Destination, Error);
    if (!Error && Present >= Asset.Size) {
        // Complete, or not this asset: the caller compares the hash.
        return {};
    }
    const std::string Url = std::format("{}/download/{}/{}", ReleasesUrl, Asset.ReleaseTag, Asset.FileName);
    return platform::DownloadUrl(Url, Destination, OnBytes, Stop);
}

}  // namespace plana::launcher
