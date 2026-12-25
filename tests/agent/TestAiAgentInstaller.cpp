#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "FakeAiAgentSource.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AiAgentInstaller.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/platform/Sha256.h"

namespace {

using namespace plana;
using agent::AiAgentInstaller;
namespace fs = std::filesystem;

constexpr std::string_view ProgramText = "the agent's program";

struct InstallerTest {
    test::ScopedTemporaryDirectory Folder{"ai_agent_installer"};
    test::FakeInternet Internet;
    fs::path AgentFolder = Folder.Path / "ai agents";
    std::unique_ptr<AiAgentInstaller> Installer = MakeInstaller();

    InstallerTest() {
        Internet.Registry = test::MakeAiAgentRegistry("1.0", platform::Sha256Hex(core::TextBytes(ProgramText)));
        Internet.Files["https://a.test/1.0/ready.exe"] = ProgramText;
        Internet.Files["https://npm.test/script.tgz"] = "script package";
    }

    [[nodiscard]] std::unique_ptr<AiAgentInstaller> MakeInstaller() {
        fs::create_directories(AgentFolder);
        return std::make_unique<AiAgentInstaller>(AgentFolder, std::make_unique<test::FakeAiAgentSource>(Internet));
    }

    core::Result<void> Install(const std::string& AgentId) {
        Installer->Start(AgentId, "Agent " + AgentId);
        return Finish();
    }

    core::Result<void> Finish() {
        for (i32 Try = 0; Try < 5000 && Installer->IsRunning(); ++Try) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return test::ValueOf(Installer->TakeResult());
    }

#if !defined(_WIN32)
    // A Node.js archive as nodejs.org offers it, for both processors.
    void OfferNode() {
        std::string Sums;
        for (const std::string_view Cpu : {"x64", "arm64"}) {
            const std::string Name = std::format("node-v24.1.0-linux-{}", Cpu);
            test::WriteTextFile(Folder.Path / Name / "bin/node", "node");
            test::WriteTextFile(Folder.Path / Name / "lib/node_modules/npm/bin/npm-cli.js", "npm");
            const fs::path Archive = Folder.Path / (Name + ".tar.gz");
            REQUIRE(
                platform::RunToEnd(
                    {.ExecutablePath = platform::FindExecutableOnPath("tar"),
                     .Arguments = {"-czf", Archive.string(), "-C", Folder.Path.string(), Name}},
                    {},
                    {}
                )
            );
            const std::vector<u8> Bytes = test::ValueOf(platform::ReadFileBytes(Archive));
            Internet.Files["https://nodejs.org/dist/latest-v24.x/" + Name + ".tar.gz"] =
                std::string(Bytes.begin(), Bytes.end());
            Sums += std::format("{}  {}.tar.gz\n", platform::Sha256Hex(Bytes), Name);
        }
        Internet.Files["https://nodejs.org/dist/latest-v24.x/SHASUMS256.txt"] = Sums;
    }
#endif
};

}  // namespace

TEST_CASE("The registry's ready program is preferred to its npm package", "[agent][ai_chat]") {
    const std::string Registry = test::MakeAiAgentRegistry("1.0", "AB");
    const agent::AiAgentRelease Ready = test::ValueOf(agent::FindAiAgentRelease(Registry, "ready", "linux-x86_64"));
    CHECK(Ready.Url == "https://a.test/1.0/ready.exe");
    CHECK(Ready.Sha256 == "ab");
    CHECK(Ready.Arguments == std::vector<std::string>{"acp"});
    const agent::AiAgentRelease Elsewhere =
        test::ValueOf(agent::FindAiAgentRelease(Registry, "ready", "darwin-x86_64"));
    CHECK(Elsewhere.Url.empty());
    CHECK(Elsewhere.NpmPackage == "ready@1.0");

    CHECK(agent::FindAiAgentRelease(Registry, "nobody", "linux-x86_64").error().Code == core::ErrorCode::NotFound);
    CHECK(
        agent::FindAiAgentRelease(test::MakeAiAgentRegistry("1.0", ""), "ready", "linux-x86_64").error().Message ==
        "the list of AI agents has no checksum for ready"
    );
    CHECK(agent::FindAiAgentRelease("<html>", "ready", "linux-x86_64").error().Code == core::ErrorCode::InvalidData);
}

TEST_CASE("An agent with a ready program is downloaded, found again and updated", "[agent][ai_chat]") {
    InstallerTest Test;
    CHECK_FALSE(Test.Installer->FindInstalled("ready").has_value());
    REQUIRE(Test.Install("ready"));
    const agent::AiAgentInstallProgress Progress = Test.Installer->GetProgress();
    CHECK(Progress.Name == "Agent ready");
    CHECK(Progress.DownloadedBytes == ProgramText.size());
    CHECK(Progress.TotalBytes == ProgramText.size());

    Test.Installer = Test.MakeInstaller();
    const platform::ProcessLaunchRequest Old = test::ValueOf(Test.Installer->FindInstalled("ready"));
    CHECK(fs::equivalent(Old.ExecutablePath, Test.AgentFolder / "ready/1.0/ready.exe"));
    CHECK(Old.Arguments == std::vector<std::string>{"acp"});
    CHECK_FALSE(fs::exists(Test.AgentFolder / "downloading"));

    Test.Internet.Registry = test::MakeAiAgentRegistry("1.1", platform::Sha256Hex(core::TextBytes(ProgramText)));
    Test.Internet.Files["https://a.test/1.1/ready.exe"] = ProgramText;
    REQUIRE(Test.Install("ready"));
    CHECK(test::ValueOf(Test.Installer->FindInstalled("ready")).ExecutablePath != Old.ExecutablePath);
    CHECK_FALSE(fs::exists(Test.AgentFolder / "ready/1.0"));

    fs::remove(Test.AgentFolder / "ready/1.1/ready.exe");
    CHECK_FALSE(Test.Installer->FindInstalled("ready").has_value());
}

TEST_CASE("A damaged or stopped download leaves no agent", "[agent][ai_chat]") {
    InstallerTest Test;
    SECTION("damaged") {
        Test.Internet.Files["https://a.test/1.0/ready.exe"] = "something else";
        const core::Result<void> Installed = Test.Install("ready");
        REQUIRE_FALSE(Installed);
        CHECK(Installed.error().Message.find("arrived damaged") != std::string::npos);
    }
    SECTION("stopped") {
        Test.Internet.HangsDownloading = true;
        Test.Installer->Start("ready", "Ready");
        CHECK(Test.Installer->IsRunning());
        Test.Installer->Cancel();
        const core::Result<void> Installed = Test.Finish();
        REQUIRE_FALSE(Installed);
        CHECK(Installed.error().Code == core::ErrorCode::Cancelled);
    }
    CHECK_FALSE(Test.Installer->FindInstalled("ready").has_value());
    CHECK_FALSE(fs::exists(Test.AgentFolder / "downloading"));
}

#if !defined(_WIN32)
TEST_CASE("An agent that is an npm package gets a Node.js of its own", "[agent][ai_chat]") {
    InstallerTest Test;
    Test.OfferNode();
    REQUIRE(Test.Install("script"));
    const platform::ProcessLaunchRequest Program = test::ValueOf(Test.Installer->FindInstalled("script"));
    CHECK(Program.ExecutablePath.starts_with(platform::PathToUtf8(Test.AgentFolder / "node")));
    CHECK(Program.ExecutablePath.ends_with("bin/node"));
    REQUIRE(Program.Arguments.size() == 2u);
    CHECK(
        fs::equivalent(Program.Arguments[0], Test.AgentFolder / "script/1.0/node_modules/@team/script/dist/index.js")
    );
    CHECK(Program.Arguments[1] == "--acp");
    CHECK(Test.Internet.NpmRuns.size() == 2u);
    CHECK(std::ranges::all_of(Test.Internet.NpmRuns, [](const std::vector<std::string>& Arguments) {
        return std::ranges::contains(Arguments, "--ignore-scripts");
    }));
    CHECK(Test.Installer->GetProgress().TotalBytes == std::string_view("script package").size());

    // Node.js is there now, so another agent does not download it again.
    Test.Internet.Files.erase("https://nodejs.org/dist/latest-v24.x/SHASUMS256.txt");
    CHECK(Test.Install("script"));
}
#endif
