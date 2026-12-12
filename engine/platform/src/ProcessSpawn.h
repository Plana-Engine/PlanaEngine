#pragma once

#include <string>
#include <vector>

#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>

#include <string_view>

#include "plana/core/Result.h"
#endif

// Helpers shared by Process.cpp (detached launch) and ChildProcess.cpp (piped child), defined in Process.cpp.
namespace plana::platform {

#if defined(_WIN32)
// UTF-8 to UTF-16 for the W Windows APIs.
[[nodiscard]] std::wstring Utf8ToWide(std::string_view Text);

// The standard handles a started process gets; a null or invalid one leaves that slot empty.
struct StandardHandles {
    HANDLE Input = nullptr;
    HANDLE Output = nullptr;
    HANDLE Error = nullptr;
};

// The one way this module starts a process: CreateProcessW handing the child exactly Handles and no other handle of
// this process (PROC_THREAD_ATTRIBUTE_HANDLE_LIST). A handle this process holds, such as an agent server's listen
// socket, never outlives its close here in a child. The given handles need not be inheritable: each is passed as an
// inheritable duplicate that is closed again before returning. DisplayPath names the program in the error.
[[nodiscard]] core::Result<PROCESS_INFORMATION> CreateProcessWithStandardHandles(
    std::string_view DisplayPath,
    const std::wstring& Application,
    std::wstring& CommandLine,
    DWORD CreationFlags,
    const std::wstring& Directory,
    const StandardHandles& Handles
);
#else
// argv for posix_spawn: executable path, then the arguments, then nullptr. The pointers point into OutStorage, which
// must outlive the spawn call.
[[nodiscard]] std::vector<char*> BuildSpawnArgv(
    const ProcessLaunchRequest& Request,
    std::vector<std::string>& OutStorage
);
#endif

}  // namespace plana::platform
