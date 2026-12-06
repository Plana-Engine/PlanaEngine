// Crashes on purpose so tests/platform/TestCrashHandler.cpp can check the crash handler's report. Arguments:
//   <report directory> <mode>
//   mode access-violation: writes through a null pointer
//   mode assert:           fails a PLANA_VERIFY
//   mode abort:            calls std::abort
//   mode exception:        throws a C++ exception nobody catches
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

#include "plana/core/Assert.h"
#include "plana/core/Types.h"
#include "plana/platform/CrashHandler.h"

#if defined(_MSC_VER)
#define PLANA_TEST_NO_INLINE __declspec(noinline)
#else
#define PLANA_TEST_NO_INLINE __attribute__((noinline))
#endif

namespace {

// Separate, never-inlined functions so the reported callstack has a known name in it.
PLANA_TEST_NO_INLINE void CrashProbeWriteThroughNull() {
    plana::i32* volatile Target = nullptr;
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

}  // namespace

// The exception mode throws out of main on purpose.
// NOLINTNEXTLINE(bugprone-exception-escape)
int main(int Argc, char** Argv) {
    if (Argc != 3) {
        std::fputs("usage: plana_test_crash_probe <report directory> <mode>\n", stderr);
        return 2;
    }
    plana::platform::InstallCrashHandler({.ReportDirectory = Argv[1]});
    const std::string_view Mode = Argv[2];
    if (Mode == "access-violation") {
        CrashProbeWriteThroughNull();
    } else if (Mode == "assert") {
        CrashProbeFailVerify(Argc);
    } else if (Mode == "abort") {
        std::abort();
    } else if (Mode == "exception") {
        CrashProbeThrow();
    }
    std::fputs("crash probe: unknown mode or no crash\n", stderr);
    return 2;
}
