#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "plana/core/Result.h"

namespace plana::platform {

struct CrashHandlerConfig {
    // Empty: DefaultCrashReportDirectory of the executable's folder.
    std::string ReportDirectory;
    // The game project's name, the folder its saves also use; "plana" for the engine's own tools.
    std::string AppFolderName = "plana";
};

// Installs the process-wide crash handler; call it first thing in main() of an executable (never in plana_tests,
// whose test framework has its own). On an unhandled crash (access violation, failed PLANA_ASSERT/PLANA_VERIFY,
// abort, uncaught C++ exception) it prints '[FATAL][Crash]' and the callstack to stderr, writes the same text to
// '<ReportDirectory>/<executable>_<time>_<pid>.txt', and on Windows also a minidump with the same name and '.dmp'.
// A second call only changes the report folder. Does nothing in sanitizer builds (see IsCrashHandlerAvailable).
void InstallCrashHandler(const CrashHandlerConfig& Config = {});

[[nodiscard]] bool IsCrashHandlerAvailable() noexcept;

// Where crash reports go by default: '<repository>/scratch/crashes' for an executable inside a checkout, else the
// per-user folder VirtualFileSystem::GetUserDataDirectory(AppFolderName)/crashes (an installed game's folder may not
// be writable), else '<ExecutableDirectory>/crashes'.
[[nodiscard]] std::string DefaultCrashReportDirectory(
    std::string_view ExecutableDirectory,
    std::string_view AppFolderName
);

[[nodiscard]] std::string GetCrashReportDirectory();

// Callstack of the calling thread, one frame per line, innermost first, without this function and SkipFrames more
// callers. Windows names each frame 'module!function (file:line)' from the PDBs; Linux prints 'module(+offset)',
// which `addr2line -f -C -e <module> <offset>` turns into a function and line.
[[nodiscard]] std::string CaptureCallstack(std::uint32_t SkipFrames = 0);

// Windows: writes a minidump of this process (all threads, stacks and the memory they point at) to Path, for
// opening with its PDBs in Visual Studio or WinDbg. IoFailed when the file cannot be written; Unsupported elsewhere.
[[nodiscard]] core::Result<void> WriteMinidump(std::string_view Path);

}  // namespace plana::platform
