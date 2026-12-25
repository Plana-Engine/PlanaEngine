#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "plana/agent/AiAgentInstaller.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Process.h"

namespace plana::test {

inline void WriteTextFile(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream(Path, std::ios::binary) << Text;
}

[[nodiscard]] inline std::string MakeAiAgentRegistry(std::string_view Version, std::string_view Sha256) {
    std::string Platforms;
    for (const std::string_view Platform : {"windows-x86_64", "windows-aarch64", "linux-x86_64", "linux-aarch64"}) {
        Platforms += std::format(
            R"({}"{}":{{"archive":"https://a.test/{}/ready.exe","cmd":"./ready.exe","args":["acp"],"sha256":"{}"}})",
            Platforms.empty() ? "" : ",",
            Platform,
            Version,
            Sha256
        );
    }
    return std::format(
        R"({{"version":"1.0.0","agents":[
            {{"id":"ready","version":"{0}","distribution":{{"binary":{{{1}}},"npx":{{"package":"ready@{0}"}}}}}},
            {{"id":"script","version":"{0}","distribution":{{"npx":{{"package":"@team/script@{0}","args":["--acp"]}}}}}}
        ]}})",
        Version,
        Platforms
    );
}

// The registry of AI agents, nodejs.org and npm, as the tests need them.
struct FakeInternet {
    std::string Registry;
    std::map<std::string, std::string> Files;
    std::vector<std::vector<std::string>> NpmRuns;
    std::atomic<bool> HangsDownloading = false;
};

class FakeAiAgentSource final : public agent::IAiAgentSource {
public:
    explicit FakeAiAgentSource(FakeInternet& InInternet)
        : Internet(InInternet) {}

    core::Result<std::string> FetchText(std::string_view Url, const std::stop_token&) override {
        if (Url.ends_with("registry.json")) {
            return Internet.Registry;
        }
        return Find(Url);
    }

    core::Result<u64> FetchSize(std::string_view Url) override {
        const core::Result<std::string> Text = Find(Url);
        return Text ? core::Result<u64>(Text->size()) : core::Fail(Text.error());
    }

    core::Result<void> Download(
        std::string_view Url,
        const std::filesystem::path& Destination,
        const std::function<void(u64)>& OnBytes,
        const std::stop_token& Stop
    ) override {
        const core::Result<std::string> Text = Find(Url);
        if (!Text) {
            return core::Fail(Text.error());
        }
        WriteTextFile(Destination, *Text);
        OnBytes(Text->size());
        while (Internet.HangsDownloading && !Stop.stop_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (Stop.stop_requested()) {
            return core::Fail(core::ErrorCode::Cancelled, "stopped");
        }
        return {};
    }

    // npm.
    core::Result<void> Run(
        const platform::ProcessLaunchRequest& Request,
        const std::filesystem::path& WorkingDirectory,
        const std::function<void()>& WhileRunning,
        const std::stop_token& Stop
    ) override {
        if (Stop.stop_requested()) {
            return core::Fail(core::ErrorCode::Cancelled, "stopped");
        }
        Internet.NpmRuns.push_back(Request.Arguments);
        if (std::ranges::contains(Request.Arguments, "--package-lock-only")) {
            WriteTextFile(WorkingDirectory / "package-lock.json", R"({"packages":{
                "":{},
                "node_modules/@team/script":{"resolved":"https://npm.test/script.tgz"},
                "node_modules/other-os":{"resolved":"https://npm.test/missing.tgz","os":["aix"]}
            }})");
            return {};
        }
        WhileRunning();
        const std::filesystem::path Package = WorkingDirectory / "node_modules/@team/script";
        WriteTextFile(Package / "package.json", R"({"bin":{"script":"dist/index.js"}})");
        WriteTextFile(Package / "dist/index.js", "script");
        return {};
    }

private:
    [[nodiscard]] core::Result<std::string> Find(std::string_view Url) const {
        const auto Found = Internet.Files.find(std::string(Url));
        if (Found == Internet.Files.end()) {
            return core::Fail(core::ErrorCode::NotFound, std::format("no {}", Url));
        }
        return Found->second;
    }

    FakeInternet& Internet;
};

}  // namespace plana::test
