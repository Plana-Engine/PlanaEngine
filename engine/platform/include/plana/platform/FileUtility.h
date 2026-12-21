#pragma once

// Plain-file helpers shared by the VFS, the file watcher and the offline tools (cooker): UTF-8 <-> std::filesystem
// path conversion, atomic writes and a file lock between processes.

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

// UTF-8 text to a path (std::filesystem would read a plain char string in the system code page on Windows).
[[nodiscard]] std::filesystem::path Utf8ToPath(std::string_view Utf8);
[[nodiscard]] std::string PathToUtf8(const std::filesystem::path& Path);

[[nodiscard]] core::Result<void> WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes);

// Holds a file open so no other process (or second lock in this one) can take it; the destructor, or the process
// ending in any way, lets it go. Refused while someone else holds it.
class ExclusiveFileLock final {
public:
    [[nodiscard]] static core::Result<ExclusiveFileLock> TryAcquire(const std::filesystem::path& Path);

    ExclusiveFileLock(ExclusiveFileLock&& Other) noexcept;
    ExclusiveFileLock& operator=(ExclusiveFileLock&&) = delete;
    ExclusiveFileLock(const ExclusiveFileLock&) = delete;
    ExclusiveFileLock& operator=(const ExclusiveFileLock&) = delete;
    ~ExclusiveFileLock();

private:
    ExclusiveFileLock(void* InWindowsHandle, i32 InDescriptor) noexcept
        : WindowsHandle(InWindowsHandle)
        , Descriptor(InDescriptor) {}

    // The open file, which holds the lock: a HANDLE on Windows, a file descriptor elsewhere.
    void* WindowsHandle = nullptr;
    i32 Descriptor = -1;
};

}  // namespace plana::platform
