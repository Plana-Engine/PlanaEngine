#pragma once

#include <string>
#include <vector>

#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>

#include <string_view>

#include "plana/core/Result.h"
#endif

namespace plana::platform {

#if defined(_WIN32)
[[nodiscard]] std::wstring Utf8ToWide(std::string_view Text);
[[nodiscard]] std::string WideToUtf8(std::wstring_view Text);

struct StandardHandles {
    HANDLE Input = nullptr;
    HANDLE Output = nullptr;
    HANDLE Error = nullptr;
};

[[nodiscard]] core::Result<PROCESS_INFORMATION> CreateProcessWithStandardHandles(
    std::string_view DisplayPath,
    const std::wstring& Application,
    std::wstring& CommandLine,
    DWORD CreationFlags,
    const std::wstring& Directory,
    const StandardHandles& Handles
);
#else
[[nodiscard]] std::vector<char*> BuildSpawnArgv(
    const ProcessLaunchRequest& Request,
    std::vector<std::string>& OutStorage
);
#endif

}  // namespace plana::platform
