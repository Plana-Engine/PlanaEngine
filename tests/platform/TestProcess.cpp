#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/core/Result.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace {

using namespace plana;

std::string MissingProgramPath() {
    return plana::test::MakeUniqueTemporaryPath("no_such_program", ".exe").generic_string();
}

}  // namespace

TEST_CASE("Launching a process names why it could not start", "[platform][process]") {
    const core::Result<void> Empty = platform::LaunchProcess(platform::ProcessLaunchOptions{});
    REQUIRE_FALSE(Empty);
    CHECK(Empty.error().Code == core::ErrorCode::InvalidData);
    CHECK(Empty.error().Message == "executable path is empty");

    const std::string Missing = MissingProgramPath();
    const core::Result<void> NotThere =
        platform::LaunchProcess(platform::ProcessLaunchOptions{.ExecutablePath = Missing});
    REQUIRE_FALSE(NotThere);
    CHECK(NotThere.error().Code == core::ErrorCode::IoFailed);
    CHECK(NotThere.error().Message.find(Missing) != std::string::npos);
#if defined(_WIN32)
    CHECK(NotThere.error().Message.find("CreateProcessW failed") != std::string::npos);
#endif
}

TEST_CASE("A child process that cannot start says why", "[platform][process]") {
    platform::ChildProcess EmptyPath;
    const core::Result<void> Empty = EmptyPath.Start(platform::ProcessLaunchOptions{}, {});
    REQUIRE_FALSE(Empty);
    CHECK(Empty.error().Code == core::ErrorCode::InvalidData);
    CHECK(Empty.error().Message == "executable path is empty");

    platform::ChildProcess MissingProgram;
    const std::string Missing = MissingProgramPath();
    const core::Result<void> NotThere =
        MissingProgram.Start(platform::ProcessLaunchOptions{.ExecutablePath = Missing}, {});
    REQUIRE_FALSE(NotThere);
    CHECK(NotThere.error().Code == core::ErrorCode::IoFailed);
    CHECK(NotThere.error().Message.find(Missing) != std::string::npos);
}

#if !defined(_WIN32)
TEST_CASE("A program that does not exit by itself is stopped", "[platform][process]") {
    platform::ChildProcess Child;
    REQUIRE(Child.Start({.ExecutablePath = "/bin/sh", .Arguments = {"-c", "echo $$; exec sleep 60"}}, {}));
    std::vector<std::string> Lines;
    for (i32 Try = 0; Try < 4000 && Lines.empty(); ++Try) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        Lines = Child.TakeOutputLines();
    }
    REQUIRE(Lines.size() == 1u);
    const auto Program = static_cast<std::uint32_t>(std::stoul(Lines.front()));
    CHECK_FALSE(platform::WaitForProcessExit(Program, std::chrono::milliseconds(1)));
    CHECK(platform::StopProcess(Program));
    CHECK(platform::WaitForProcessExit(Program, std::chrono::milliseconds(1)));
}

TEST_CASE("Terminate reaches a process the child started and left behind", "[platform][process]") {
    platform::ChildProcess Child;
    REQUIRE(Child.Start({.ExecutablePath = "/bin/sh", .Arguments = {"-c", "sleep 60 & exit 3"}}, {}));
    const auto Start = std::chrono::steady_clock::now();
    while (Child.IsRunning() && std::chrono::steady_clock::now() - Start < std::chrono::seconds(20)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE_FALSE(Child.IsRunning());
    Child.Terminate();
    CHECK(std::chrono::steady_clock::now() - Start < std::chrono::seconds(30));
}

TEST_CASE("A child process reports how it ended", "[platform][process]") {
    platform::ChildProcess Child;
    REQUIRE(Child.Start({.ExecutablePath = "/bin/sh", .Arguments = {"-c", "exit 3"}}, {}));
    std::optional<i32> Code;
    for (i32 Try = 0; Try < 4000 && !Code; ++Try) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        Code = Child.TryGetExitCode();
    }
    CHECK(Code == 3);
}

TEST_CASE("RunProcess returns everything the program wrote and its exit code", "[platform][process]") {
    const core::Result<platform::FinishedProcess> Finished = platform::RunProcess(
        {.ExecutablePath = "/bin/sh", .Arguments = {"-c", "echo one; echo two; echo bad >&2; cat; exit 3"}},
        {}
    );
    REQUIRE(Finished);
    CHECK(Finished->ExitCode == 3);
    CHECK(Finished->OutputLines == std::vector<std::string>{"one", "two"});
    CHECK(Finished->ErrorLines == std::vector<std::string>{"bad"});
    CHECK_FALSE(platform::RunProcess({.ExecutablePath = MissingProgramPath()}, {}));
}

TEST_CASE("A child process gets every byte written to it, also when it reads late", "[platform][process]") {
    platform::ChildProcess Child;
    REQUIRE(
        Child.Start({.ExecutablePath = "/bin/sh", .Arguments = {"-c", "sleep 0.2; test $(wc -c) -eq 3000000"}}, {})
    );
    CHECK(Child.Write(std::string(3'000'000, 'a')));
    Child.CloseInput();
    std::optional<i32> Code;
    for (i32 Try = 0; Try < 4000 && !Code; ++Try) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        Code = Child.TryGetExitCode();
    }
    CHECK(Code == 0);
}
#endif

#if defined(_WIN32)
TEST_CASE("A detached process gets this process's standard handles and no other", "[platform][process]") {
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
    const core::Result<void> Launched = platform::LaunchProcess(
        platform::ProcessLaunchOptions{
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
