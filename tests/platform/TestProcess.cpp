#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/core/Result.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/Process.h"

namespace {

using namespace plana;

// An absolute path to a program that does not exist, so no PATH search can find one.
std::string MissingProgramPath() {
    return plana::test::MakeUniqueTemporaryPath("no_such_program", ".exe").generic_string();
}

}  // namespace

TEST_CASE("Launching a process names why it could not start", "[platform][process]") {
    const core::Result<void> Empty = platform::LaunchDetachedProcess(platform::ProcessLaunchRequest{});
    REQUIRE_FALSE(Empty);
    CHECK(Empty.error().Code == core::ErrorCode::InvalidData);
    CHECK(Empty.error().Message == "executable path is empty");

    const std::string Missing = MissingProgramPath();
    const core::Result<void> NotThere =
        platform::LaunchDetachedProcess(platform::ProcessLaunchRequest{.ExecutablePath = Missing});
    REQUIRE_FALSE(NotThere);
    CHECK(NotThere.error().Code == core::ErrorCode::IoFailed);
    CHECK(NotThere.error().Message.find(Missing) != std::string::npos);
}

TEST_CASE("A child process that cannot start says why", "[platform][process]") {
    platform::ChildProcess EmptyPath;
    const core::Result<void> Empty = EmptyPath.Start(platform::ProcessLaunchRequest{}, {});
    REQUIRE_FALSE(Empty);
    CHECK(Empty.error().Code == core::ErrorCode::InvalidData);
    CHECK(Empty.error().Message == "executable path is empty");

    platform::ChildProcess MissingProgram;
    const std::string Missing = MissingProgramPath();
    const core::Result<void> NotThere =
        MissingProgram.Start(platform::ProcessLaunchRequest{.ExecutablePath = Missing}, {});
    REQUIRE_FALSE(NotThere);
    CHECK(NotThere.error().Code == core::ErrorCode::IoFailed);
    CHECK(NotThere.error().Message.find(Missing) != std::string::npos);
}
