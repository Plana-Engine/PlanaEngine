#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Process.h"

namespace plana::agent {

// How the installer reaches the internet and runs npm; tests give their own. Called on the installer's worker thread.
class IAiAgentSource {
public:
    IAiAgentSource() = default;
    IAiAgentSource(const IAiAgentSource&) = delete;
    IAiAgentSource& operator=(const IAiAgentSource&) = delete;
    virtual ~IAiAgentSource() = default;

    [[nodiscard]] virtual core::Result<std::string> FetchText(std::string_view Url, const std::stop_token& Stop) = 0;
    [[nodiscard]] virtual core::Result<u64> FetchSize(std::string_view Url) = 0;
    // As platform::DownloadUrl.
    [[nodiscard]] virtual core::Result<void> Download(
        std::string_view Url,
        const std::filesystem::path& Destination,
        const std::function<void(u64)>& OnBytes,
        const std::stop_token& Stop
    ) = 0;
    // As platform::RunToEnd.
    [[nodiscard]] virtual core::Result<void> Run(
        const platform::ProcessLaunchRequest& Request,
        const std::filesystem::path& WorkingDirectory,
        const std::function<void()>& WhileRunning,
        const std::stop_token& Stop
    ) = 0;
};

[[nodiscard]] std::unique_ptr<IAiAgentSource> MakeInternetAiAgentSource();

// One agent as the Agent Client Protocol registry offers it for one platform.
struct AiAgentRelease {
    std::string Version;
    // A ready program; empty Url: the registry has none for the platform, and NpmPackage runs on Node.js.
    std::string Url;
    std::string Sha256;
    std::string Program;
    std::string NpmPackage;
    std::vector<std::string> Arguments;
};

// Platform: a key of the registry, such as "windows-x86_64".
[[nodiscard]] core::Result<AiAgentRelease> FindAiAgentRelease(
    std::string_view RegistryText,
    std::string_view AgentId,
    std::string_view Platform
);

struct AiAgentInstallProgress {
    // What is being downloaded: "Codex" or the Node.js it runs on.
    std::string Name;
    u64 DownloadedBytes = 0;
    // 0 until it is known.
    u64 TotalBytes = 0;
};

// Downloads the programs that connect the Editor's AI chat to an AI, from the public registry of the Agent Client
// Protocol, into one folder; nothing is installed on the PC. An agent that is only an npm package gets a Node.js in the
// same folder.
//   <folder>/<agent id>/<version>/    one agent
//   <folder>/node/<version>/          Node.js
//   <folder>/<either>/installed.json  how to start it
class AiAgentInstaller final {
public:
    AiAgentInstaller(std::filesystem::path InFolder, std::unique_ptr<IAiAgentSource> InSource);
    ~AiAgentInstaller();

    AiAgentInstaller(const AiAgentInstaller&) = delete;
    AiAgentInstaller& operator=(const AiAgentInstaller&) = delete;

    // How to start the agent; nullopt when it is not downloaded.
    [[nodiscard]] std::optional<platform::ProcessLaunchRequest> FindInstalled(std::string_view AgentId) const;

    // Downloads the newest version in the background. Does nothing while a download runs.
    void Start(std::string AgentId, std::string DisplayName);
    void Cancel();
    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] AiAgentInstallProgress GetProgress() const;
    // The outcome, once, when the download has ended. ErrorCode::Cancelled after Cancel.
    [[nodiscard]] std::optional<core::Result<void>> TakeResult();

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
