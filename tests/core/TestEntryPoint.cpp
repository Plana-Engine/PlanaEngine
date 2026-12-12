#include <catch2/catch_test_macros.hpp>
#include <stdexcept>

#include "plana/core/EntryPoint.h"

using plana::i32;
using plana::core::RunEntryPoint;

namespace {

i32 ExitWithTwo() {
    return 2;
}

i32 ThrowStandardException() {
    throw std::runtime_error("disk full");
}

i32 ThrowNonStandardException() {
    throw 7;
}

}  // namespace

TEST_CASE("An entry point returns its body's exit code", "[core][entry_point]") {
    CHECK(RunEntryPoint("Test", ExitWithTwo) == 2);
}

TEST_CASE("An exception escaping an entry point exits with code 1", "[core][entry_point]") {
    CHECK(RunEntryPoint("Test", ThrowStandardException) == 1);
    CHECK(RunEntryPoint("Test", ThrowNonStandardException) == 1);
}
