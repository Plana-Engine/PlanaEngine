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
#include "plana/runtime/Runtime.h"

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
            {"SchemaVersion", 1},
            {"Title", Name},
            {"Steps", plana::core::Json::MakeArray({{{"Do", "Step"}, {"DurationSec", 1.0}}})},
            {"Goal",
             plana::core::Json::MakeArray(
                 {{{"Tool", "perf_inspect"}, {"Path", "/FramesExecuted"}, {"AtLeast", FramesAtLeast}}}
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
            std::string(R"({"jsonrpc":"2.0","id":1,"method":"playtest_run","params":{"Path":)") +
            R"("engine://playtests/)" + Name + R"(.playtest.json"}})";
        const std::array<std::string_view, 4> Args = {"--content-root", Root, "--rpc", Request};
        return plana::cli::RunCli(Args);
    };
    CHECK(Run("reached") == 0);
    CHECK(Run("missed") == 5);
}
