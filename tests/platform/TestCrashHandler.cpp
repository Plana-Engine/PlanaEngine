#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/CrashHandler.h"
#include "plana/platform/FileSystem.h"

#ifndef PLANA_TEST_CRASH_PROBE_PATH
#define PLANA_TEST_CRASH_PROBE_PATH "plana_test_crash_probe"
#endif

namespace {

struct CrashProbeResult {
    plana::i32 ExitCode = 0;
    std::string ErrorOutput;
    std::vector<std::filesystem::path> ReportFiles;
};

CrashProbeResult RunCrashProbe(const std::filesystem::path& Directory, const std::string& Mode) {
    plana::platform::ChildProcess Probe;
    REQUIRE(Probe.Start({.ExecutablePath = PLANA_TEST_CRASH_PROBE_PATH, .Arguments = {Directory.string(), Mode}}, {})
                .has_value());
    CrashProbeResult Result;
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    std::optional<plana::i32> ExitCode;
    while (!(ExitCode = Probe.TryGetExitCode()).has_value() && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(ExitCode.has_value());
    Result.ExitCode = ExitCode.value_or(0);
    for (const std::string& Line : Probe.TakeErrorLines()) {
        Result.ErrorOutput += Line;
        Result.ErrorOutput += '\n';
    }
    std::error_code DirectoryError;
    for (const auto& Entry : std::filesystem::directory_iterator(Directory, DirectoryError)) {
        Result.ReportFiles.push_back(Entry.path());
    }
    return Result;
}

bool HasReportWithExtension(const CrashProbeResult& Result, const std::string& Extension) {
    for (const std::filesystem::path& Path : Result.ReportFiles) {
        std::error_code Error;
        if (Path.extension() == Extension && std::filesystem::file_size(Path, Error) > 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

TEST_CASE("Callstack capture lists the calling frames", "[platform][crash]") {
    const std::string Callstack = plana::platform::CaptureCallstack();
    INFO(Callstack);
    CHECK(Callstack.find("#0") != std::string::npos);
    CHECK(Callstack.find("#1") != std::string::npos);
#if defined(_WIN32)
    CHECK(Callstack.find("plana_tests!") != std::string::npos);
#endif
}

TEST_CASE("Crash handler is not installed in the test process", "[platform][crash]") {
    CHECK(plana::platform::GetCrashReportDirectory().empty());
}

TEST_CASE("Crash reports go to the checkout's scratch folder, else to the player's data folder", "[platform][crash]") {
    const plana::test::ScopedTemporaryDirectory Directory("crash_handler_default_directory");
    const std::filesystem::path Checkout = Directory.Path / "checkout";
    std::filesystem::create_directories(Checkout / "content");
    std::filesystem::create_directories(Checkout / "engine");
    std::filesystem::create_directories(Checkout / "build" / "bin");
    std::ofstream(Checkout / "CMakeLists.txt") << "project(x)";
    CHECK(
        std::filesystem::path(
            plana::platform::DefaultCrashReportDirectory((Checkout / "build" / "bin").string(), "demo")
        ) == Checkout / "scratch" / "crashes"
    );

    const std::filesystem::path Installed = Directory.Path / "installed";
    const std::string UserData = plana::platform::VirtualFileSystem::GetUserDataDirectory("demo");
    const std::filesystem::path Expected =
        UserData.empty() ? Installed / "crashes" : std::filesystem::path(UserData) / "crashes";
    CHECK(std::filesystem::path(plana::platform::DefaultCrashReportDirectory(Installed.string(), "demo")) == Expected);
    CHECK(std::filesystem::path(UserData).filename() == (UserData.empty() ? "" : "demo"));
}

TEST_CASE("Minidump writing works on Windows only", "[platform][crash]") {
    const plana::test::ScopedTemporaryDirectory Directory("crash_handler_minidump");
    const std::filesystem::path DumpPath = Directory.Path / "manual.dmp";
    const plana::core::Result<void> Written = plana::platform::WriteMinidump(DumpPath.string());
#if defined(_WIN32)
    if (!Written) {
        FAIL(Written.error().Message);
    }
    std::error_code SizeError;
    CHECK(std::filesystem::file_size(DumpPath, SizeError) > 0);
#else
    REQUIRE_FALSE(Written.has_value());
    CHECK(Written.error().Code == plana::core::ErrorCode::Unsupported);
#endif
}

TEST_CASE("Crash handler reports each kind of crash with a callstack", "[platform][crash]") {
    if (!plana::platform::IsCrashHandlerAvailable()) {
        SKIP("sanitizer builds report crashes with the sanitizer's own handler");
    }
    struct CrashCase {
        std::string Mode;
        std::string Reason;
        std::string Frame;
    };
#if defined(_WIN32)
    const std::vector<CrashCase> Cases = {
        {.Mode = "access-violation",
         .Reason = "access violation (write of address 0x0)",
         .Frame = "CrashProbeWriteThroughNull"},
        {.Mode = "assert", .Reason = "failed PLANA_ASSERT/PLANA_VERIFY", .Frame = "CrashProbeFailVerify"},
        {.Mode = "abort", .Reason = "abort() called", .Frame = "plana_test_crash_probe!main"},
        {.Mode = "exception", .Reason = "uncaught C++ exception", .Frame = "CrashProbeThrow"},
        {.Mode = "heap-corruption", .Reason = "heap corruption", .Frame = "CrashProbeBreakHeap"},
        {.Mode = "stack-overflow", .Reason = "stack overflow", .Frame = "CrashProbeRecurse"},
    };
#else
    const std::vector<CrashCase> Cases = {
        {.Mode = "access-violation", .Reason = "SIGSEGV", .Frame = "plana_test_crash_probe"},
        {.Mode = "assert", .Reason = "failed PLANA_ASSERT/PLANA_VERIFY", .Frame = "plana_test_crash_probe"},
        {.Mode = "abort", .Reason = "abort (SIGABRT)", .Frame = "plana_test_crash_probe"},
        {.Mode = "exception", .Reason = "uncaught C++ exception", .Frame = "plana_test_crash_probe"},
        {.Mode = "heap-corruption", .Reason = "abort (SIGABRT)", .Frame = "plana_test_crash_probe"},
        {.Mode = "stack-overflow", .Reason = "SIGSEGV", .Frame = "plana_test_crash_probe"},
    };
#endif
    for (const CrashCase& Case : Cases) {
        DYNAMIC_SECTION(Case.Mode) {
            const plana::test::ScopedTemporaryDirectory Directory("crash_handler_" + Case.Mode);
            const CrashProbeResult Result = RunCrashProbe(Directory.Path, Case.Mode);
            INFO(Result.ErrorOutput);
            CHECK(Result.ExitCode != 0);
            CHECK(Result.ErrorOutput.find("[FATAL][Crash] ") != std::string::npos);
            CHECK(Result.ErrorOutput.find(Case.Reason) != std::string::npos);
            CHECK(Result.ErrorOutput.find("[FATAL][Crash] random seed: 42\n") != std::string::npos);
            CHECK(Result.ErrorOutput.find("callstack:") != std::string::npos);
            CHECK(Result.ErrorOutput.find(Case.Frame) != std::string::npos);
            CHECK(Result.ErrorOutput.find("crash probe: unknown mode") == std::string::npos);
            CHECK(HasReportWithExtension(Result, ".txt"));
#if defined(_WIN32)
            CHECK(HasReportWithExtension(Result, ".dmp"));
            CHECK(Result.ErrorOutput.find("minidump: ") != std::string::npos);
#endif
        }
    }
}

TEST_CASE("A crash starts the asked program, which finds the report and can crash in turn", "[platform][crash]") {
    if (!plana::platform::IsCrashHandlerAvailable()) {
        SKIP("sanitizer builds report crashes with the sanitizer's own handler");
    }
    const plana::test::ScopedTemporaryDirectory Directory("crash_handler_relaunch");
    const CrashProbeResult Crashed = RunCrashProbe(Directory.Path, "relaunch");
    CHECK(Crashed.ExitCode != 0);

    const auto CountReports = [&Directory] {
        const std::filesystem::directory_iterator Files(Directory.Path);
        return std::ranges::count_if(Files, [](const std::filesystem::directory_entry& File) {
            return File.path().extension() == ".txt" && File.path().filename() != "relaunched.txt";
        });
    };
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (CountReports() < 2 && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(CountReports() == 2);
    std::ostringstream Found;
    Found << std::ifstream(Directory.Path / "relaunched.txt").rdbuf();
    INFO(Found.str());
    CHECK(std::filesystem::path(Found.str()).parent_path() == Directory.Path);
    CHECK(std::filesystem::is_regular_file(Found.str()));
}
