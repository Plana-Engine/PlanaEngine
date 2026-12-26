#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentIpcClient.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/cli/CliApp.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"

namespace {

[[nodiscard]] plana::u16 FindFreeAgentPort() {
    const plana::test::ScopedTemporaryDirectory Tokens("plana_cli_free_port");
    plana::runtime::Runtime Engine;
    plana::agent::EditorCommandRegistry Commands(Engine);
    plana::agent::AgentIpcServer Server(Commands, "test");
    REQUIRE(Server.Start({.Port = 0, .TokenDirectory = Tokens.Path.string()}));
    return Server.GetBoundPort();
}

// Runs plana with an agent port, gives a client time to see frames go by, and asks it to quit.
[[nodiscard]] plana::u64 CountFramesUntilQuit(std::vector<std::string> Args) {
    using namespace std::chrono_literals;
    const plana::u16 Port = FindFreeAgentPort();
    Args.insert(Args.end(), {"--agent-port", std::to_string(Port)});
    plana::i32 ExitCode = -1;
    plana::u64 Frames = 0;
    {
        const std::jthread Plana([&Args, &ExitCode] {
            const std::vector<std::string_view> Views(Args.begin(), Args.end());
            ExitCode = plana::cli::RunCli(Views);
        });
        plana::agent::AgentIpcClient Client;
        const auto Deadline = std::chrono::steady_clock::now() + 30s;
        while (!Client.Connect(Port) && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(20ms);
        }
        REQUIRE(Client.IsConnected());
        std::this_thread::sleep_for(200ms);
        const auto Measured = Client.Call("perf_inspect", plana::core::Json::MakeObject());
        CHECK(Client.Call("engine_quit", plana::core::Json::MakeObject()));
        REQUIRE(Measured);
        Frames = (*Measured)["result"]["frames_executed"].AsU64().value_or(0);
    }
    CHECK(ExitCode == 0);
    return Frames;
}

}  // namespace

TEST_CASE("The plana entry point prints help and exits with code 0", "[cli]") {
    std::array<char, 6> Program = {'p', 'l', 'a', 'n', 'a', '\0'};
    std::array<char, 7> Help = {'-', '-', 'h', 'e', 'l', 'p', '\0'};
    std::array<char*, 2> Argv = {Program.data(), Help.data()};
    CHECK(plana::cli::RunMain(2, Argv.data(), nullptr, plana::runtime::GameProjectConfig{}) == 0);
}

TEST_CASE("plana --rpc playtest_run exits with code 5 when the scenario misses its goal", "[cli][playtest]") {
    const plana::test::ScopedConsoleSilence Silence;
    const plana::test::ScopedTemporaryDirectory Content("plana_cli_playtest");
    std::filesystem::create_directories(Content.Path / "playtests");
    const auto WriteScenario = [&Content](const char* Name, plana::i32 FramesAtLeast) {
        const plana::core::Json Scenario{
            {"schema_version", 1},
            {"title", Name},
            {"steps", plana::core::Json::MakeArray({{{"do", "Step"}, {"duration_sec", 1.0}}})},
            {"goal",
             plana::core::Json::MakeArray(
                 {{{"tool", "perf_inspect"}, {"path", "/frames_executed"}, {"at_least", FramesAtLeast}}}
             )},
        };
        std::ofstream(Content.Path / "playtests" / (std::string(Name) + ".playtest.json"))
            << plana::core::ToCanonicalJsonText(Scenario);
    };
    WriteScenario("reached", 60);
    WriteScenario("missed", 6000);
    const auto Run = [&Content](const char* Name) {
        const std::string Root = Content.Path.generic_string();
        const std::string Request =
            std::string(R"({"jsonrpc":"2.0","id":1,"method":"playtest_run","params":{"path":)") +
            R"("engine://playtests/)" + Name + R"(.playtest.json"}})";
        const std::array<std::string_view, 4> Args = {"--content-root", Root, "--rpc", Request};
        return plana::cli::RunCli(Args);
    };
    CHECK(Run("reached") == 0);
    CHECK(Run("missed") == 5);
}

TEST_CASE("plana --rpc answers a request without an id and fails with code 5 when it fails", "[cli]") {
    const plana::test::ScopedConsoleSilence Silence;
    const auto Run = [](std::string_view Request) {
        const std::array<std::string_view, 2> Args = {"--rpc", Request};
        return plana::cli::RunCli(Args);
    };
    CHECK(Run(R"({"method":"engine_state"})") == 0);
    CHECK(Run(R"({"method":"scene_open"})") == 5);
    CHECK(Run(R"([{"method":"engine_state"},{"method":"scene_open"}])") == 5);
}

TEST_CASE("plana without a window runs until engine_quit with --agent-port and as a --host", "[cli][agent]") {
    const plana::test::ScopedConsoleSilence Silence;
    CHECK(CountFramesUntilQuit({}) == 0);
    CHECK(CountFramesUntilQuit({"--host", "0"}) > 0);
}
