#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "plana/cli/CliApp.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"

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

TEST_CASE("plana --agent-port without a window ends after engine_quit", "[cli][agent]") {
    const plana::test::ScopedConsoleSilence Silence;
    const std::array<std::string_view, 4> Args = {"--agent-port", "0", "--rpc", R"({"method":"engine_quit"})"};
    CHECK(plana::cli::RunCli(Args) == 0);
}
