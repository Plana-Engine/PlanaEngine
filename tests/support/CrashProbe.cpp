// Crashes on purpose so tests/platform/TestCrashHandler.cpp can check the crash handler's report. Arguments:
//   <report directory> <mode>
//   mode access-violation: writes through a null pointer
//   mode assert:           fails a PLANA_VERIFY
//   mode abort:            calls std::abort
//   mode exception:        throws a C++ exception nobody catches
//   mode relaunch:         crashes after asking for a start with mode `after-<its process number>`
//   mode after-<number>:   waits for that process to end and writes the path of its crash report to relaunched.txt
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <stdexcept>
#include <string_view>

#include "plana/core/Assert.h"
#include "plana/core/Types.h"
#include "plana/platform/CrashHandler.h"
#include "plana/platform/Process.h"

#if defined(_MSC_VER)
#define PLANA_TEST_NO_INLINE __declspec(noinline)
#else
#define PLANA_TEST_NO_INLINE __attribute__((noinline))
#endif

namespace {

PLANA_TEST_NO_INLINE void CrashProbeWriteThroughNull() {
    // Both volatile: an optimizer may drop a write through null, not a volatile one.
    volatile plana::i32* volatile Target = nullptr;
    // The crash is the point of this function.
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
    *Target = 42;
}

PLANA_TEST_NO_INLINE void CrashProbeFailVerify(plana::i32 Value) {
    PLANA_VERIFY(Value == 0, "crash probe assertion, value {}", Value);
}

PLANA_TEST_NO_INLINE void CrashProbeThrow() {
    throw std::runtime_error("crash probe exception");
}

// Itself crashes afterwards, to show that a started process still reports its own crash.
plana::i32 CrashProbeStartedAfter(const std::filesystem::path& Directory, plana::u32 CrashedProcess) {
    if (!plana::platform::WaitForProcessExit(CrashedProcess, std::chrono::seconds(30))) {
        return 3;
    }
    const std::filesystem::path Partial = Directory / "relaunched.part";
    std::ofstream(Partial) << plana::platform::FindCrashReport(CrashedProcess);
    std::filesystem::rename(Partial, Directory / "relaunched.txt");
    CrashProbeWriteThroughNull();
    return 0;
}

}  // namespace

int main(int Argc, char** Argv) {
    if (Argc != 3) {
        std::fputs("usage: plana_test_crash_probe <report directory> <mode>\n", stderr);
        return 2;
    }
    plana::platform::InstallCrashHandler({.ReportDirectory = Argv[1]});
    plana::platform::SetCrashReportNote("random seed: 42");
    const std::string_view Mode = Argv[2];
    if (Mode == "access-violation") {
        CrashProbeWriteThroughNull();
    } else if (Mode == "assert") {
        CrashProbeFailVerify(Argc);
    } else if (Mode == "abort") {
        std::abort();
    } else if (Mode == "exception") {
        CrashProbeThrow();
    } else if (Mode == "relaunch") {
        plana::platform::SetCrashRelaunch(
            plana::platform::ProcessLaunchRequest{
                .ExecutablePath = plana::platform::GetCurrentExecutablePath(),
                .Arguments = {Argv[1], std::format("after-{}", plana::platform::GetCurrentProcessIdentifier())},
            }
        );
        CrashProbeWriteThroughNull();
    } else if (Mode.starts_with("after-")) {
        return CrashProbeStartedAfter(Argv[1], static_cast<plana::u32>(std::strtoul(Argv[2] + 6, nullptr, 10)));
    }
    std::fputs("crash probe: unknown mode or no crash\n", stderr);
    return 2;
}
