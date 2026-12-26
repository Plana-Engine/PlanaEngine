#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/platform/Process.h"

namespace plana::platform {

struct CrashHandlerConfig {
    std::string ReportDirectory;
    std::string AppFolderName = "plana";
};

void InstallCrashHandler(const CrashHandlerConfig& Config = {});

[[nodiscard]] bool IsCrashHandlerAvailable() noexcept;

[[nodiscard]] std::string DefaultCrashReportDirectory(
    std::string_view ExecutableDirectory,
    std::string_view AppFolderName
);

[[nodiscard]] std::string GetCrashReportDirectory();

// One line every later crash report holds.
void SetCrashReportNote(std::string Note);

// What to start once a crash is reported; nullopt: nothing. On Windows not started under a debugger.
void SetCrashRelaunch(std::optional<ProcessLaunchRequest> Request);

// What a message box says after a crash, before the report's path, while nothing is started again. Only on Windows, and
// not under a debugger.
void SetCrashNotice(std::string Text);

// The report a crashed process of this program left in the report directory; empty when it left none.
[[nodiscard]] std::string FindCrashReport(std::uint32_t ProcessIdentifier);

[[nodiscard]] std::string CaptureCallstack(std::uint32_t SkipFrames = 0);

[[nodiscard]] core::Result<void> WriteMinidump(std::string_view Path);

}  // namespace plana::platform
