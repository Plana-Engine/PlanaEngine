#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/core/Result.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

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

#if defined(_WIN32)
TEST_CASE("A detached process gets this process's standard handles and no other", "[platform][process]") {
    // An inheritable pipe stands for any handle this process holds (an agent server's listen socket): a child that
    // inherited the write end would keep the pipe open while it runs.
    SECURITY_ATTRIBUTES Inheritable{
        .nLength = sizeof(SECURITY_ATTRIBUTES),
        .lpSecurityDescriptor = nullptr,
        .bInheritHandle = TRUE
    };
    HANDLE ReadEnd = nullptr;
    HANDLE WriteEnd = nullptr;
    REQUIRE(CreatePipe(&ReadEnd, &WriteEnd, &Inheritable, 0) != FALSE);

    const std::filesystem::path Command = R"(C:\Windows\System32\cmd.exe)";
    REQUIRE(std::filesystem::exists(Command));
    // Lives about four seconds, longer than the check below takes.
    const core::Result<void> Launched = platform::LaunchDetachedProcess(
        platform::ProcessLaunchRequest{
            .ExecutablePath = Command.string(),
            .Arguments = {"/c", "ping -n 5 127.0.0.1 >nul"}
        }
    );
    REQUIRE(Launched);

    CloseHandle(WriteEnd);
    DWORD Available = 0;
    const BOOL StillWritable = PeekNamedPipe(ReadEnd, nullptr, 0, nullptr, &Available, nullptr);
    const DWORD PeekError = GetLastError();
    CloseHandle(ReadEnd);
    CHECK(StillWritable == FALSE);
    CHECK(PeekError == ERROR_BROKEN_PIPE);
}
#endif
