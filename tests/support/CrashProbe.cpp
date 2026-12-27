// Crashes on purpose so tests/platform/TestCrashHandler.cpp can check the crash handler's report. Arguments:
//   <report directory> <mode>
//   mode access-violation: writes through a null pointer
//   mode assert:           fails a PLANA_VERIFY
//   mode abort:            calls std::abort
//   mode exception:        throws a C++ exception nobody catches
//   mode heap-corruption: overwrites memory next to a heap block
//   mode stack-overflow:  overflows the stack of a thread other than the main one
//   mode relaunch:         crashes after asking for a start with mode `after-<its process number>`
//   mode after-<number>:   waits for that process to end and writes the path of its crash report to relaunched.txt
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <latch>
#include <stdexcept>
#include <string_view>
#include <thread>

#include "plana/core/Assert.h"
#include "plana/core/Thread.h"
#include "plana/core/Types.h"
#include "plana/platform/CrashHandler.h"
#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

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

// The heap finds the damage in a later call, while it holds its own lock.
PLANA_TEST_NO_INLINE void CrashProbeBreakHeap() {
#if defined(_WIN32)
    void* const Block = HeapAlloc(GetProcessHeap(), 0, 64);
    volatile char* const Header = static_cast<char*>(Block) - 16;
    for (plana::usize Index = 0; Index < 16; ++Index) {
        Header[Index] = 'A';
    }
    // Volatile: without work after it, an optimizer turns this call into a jump and the callstack loses this function.
    [[maybe_unused]] const volatile BOOL Freed = HeapFree(GetProcessHeap(), 0, Block);
#else
    // glibc takes its lock only once a second thread runs.
    std::latch Never(1);
    const std::jthread Second = plana::core::StartThread([&Never] {
        Never.wait();
    });
    constexpr plana::usize BlockBytes = 4000;
    constexpr plana::usize BytesOfNextBlock = 16;
    // The first blocks fill the gaps, so that the last one lies at the end of the heap.
    for (plana::u32 Block = 0; Block < 200; ++Block) {
        volatile char* const Memory = static_cast<char*>(std::malloc(BlockBytes));
        for (plana::usize Index = 0; Block > 100 && Index < BlockBytes + BytesOfNextBlock; ++Index) {
            Memory[Index] = 'A';
        }
    }
#endif
}

PLANA_TEST_NO_INLINE plana::i32 CrashProbeRecurse(plana::i32 Depth) {
    std::array<char, 4096> Memory{};
    volatile char* const Local = Memory.data();
    Local[0] = static_cast<char>(Depth);
    constexpr plana::i32 DeeperThanAnyStack = 1'000'000;
    return Depth < DeeperThanAnyStack ? CrashProbeRecurse(Depth + 1) + Local[0] : 0;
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
    } else if (Mode == "heap-corruption") {
        CrashProbeBreakHeap();
    } else if (Mode == "stack-overflow") {
        plana::core::StartThread([] {
            return CrashProbeRecurse(0);
        }).join();
    } else if (Mode == "relaunch") {
        plana::platform::SetCrashRelaunch(
            plana::platform::ProcessLaunchOptions{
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
