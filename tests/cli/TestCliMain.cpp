#include <array>
#include <catch2/catch_test_macros.hpp>

#include "plana/cli/CliApp.h"
#include "plana/runtime/Runtime.h"

TEST_CASE("The plana entry point prints help and exits with code 0", "[cli]") {
    std::array<char, 6> Program = {'p', 'l', 'a', 'n', 'a', '\0'};
    std::array<char, 7> Help = {'-', '-', 'h', 'e', 'l', 'p', '\0'};
    std::array<char*, 2> Argv = {Program.data(), Help.data()};
    CHECK(plana::cli::RunMain(2, Argv.data(), nullptr, plana::runtime::GameProjectConfig{}) == 0);
}
