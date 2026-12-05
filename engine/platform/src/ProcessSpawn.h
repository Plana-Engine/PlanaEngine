#pragma once

#include <string>
#include <vector>

#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <string_view>
#endif

// Helpers shared by Process.cpp (detached launch) and ChildProcess.cpp (piped child), defined in Process.cpp.
namespace plana::platform {

#if defined(_WIN32)
// UTF-8 to UTF-16 for the W Windows APIs.
[[nodiscard]] std::wstring Utf8ToWide(std::string_view Text);
#else
// argv for posix_spawn: executable path, then the arguments, then nullptr. The pointers point into OutStorage, which
// must outlive the spawn call.
[[nodiscard]] std::vector<char*> BuildSpawnArgv(
    const ProcessLaunchRequest& Request,
    std::vector<std::string>& OutStorage
);
#endif

}  // namespace plana::platform
