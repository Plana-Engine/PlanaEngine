#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

[[nodiscard]] std::filesystem::path Utf8ToPath(std::string_view Utf8);
[[nodiscard]] std::string PathToUtf8(const std::filesystem::path& Path);

[[nodiscard]] std::string LocalTimeStampForFileName();

[[nodiscard]] core::Result<std::vector<u8>> ReadFileBytes(const std::filesystem::path& Path);
[[nodiscard]] core::Result<std::string> ReadFileText(const std::filesystem::path& Path);
[[nodiscard]] core::Result<void> WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes);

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

    void* WindowsHandle = nullptr;
    i32 Descriptor = -1;
};

}  // namespace plana::platform
