#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

[[nodiscard]] std::filesystem::path Utf8ToPath(std::string_view Utf8);
[[nodiscard]] std::string PathToUtf8(const std::filesystem::path& Path);

[[nodiscard]] std::string LocalTimeStampForFileName();
// "14:03:59" in the computer's time zone.
[[nodiscard]] std::string ShowLocalTimeOfDay(u64 UnixNs);

// Differs after a write; cheap, because the content is not read.
struct FileStamp {
    std::filesystem::file_time_type WriteTime{};
    u64 SizeBytes = 0;

    [[nodiscard]] bool operator==(const FileStamp&) const = default;
};

// Nothing when it is not a file. A listed folder's entry often holds the answer already.
[[nodiscard]] std::optional<FileStamp> ReadFileStamp(const std::filesystem::directory_entry& Entry);
[[nodiscard]] std::optional<FileStamp> ReadFileStamp(const std::filesystem::path& Path);

// Reading a file that does not exist fails with NotFound, any other failure with another code.
[[nodiscard]] core::Result<std::vector<u8>> ReadFileBytes(const std::filesystem::path& Path);
[[nodiscard]] core::Result<std::string> ReadFileText(const std::filesystem::path& Path);
[[nodiscard]] core::Result<core::Json> ReadJsonFile(const std::filesystem::path& Path);

enum class FileReaders : u8 {
    Everyone,
    Owner,
};

[[nodiscard]] core::Result<void> WriteFileAtomic(
    const std::filesystem::path& TargetPath,
    std::span<const u8> Bytes,
    FileReaders Readers = FileReaders::Everyone
);
[[nodiscard]] core::Result<void> AppendToFile(const std::filesystem::path& TargetPath, std::span<const u8> Bytes);

// The system frees it when its process ends, however that happens.
class ExclusiveFileLock final {
public:
    // Waits in the system's queue until every earlier holder is done.
    [[nodiscard]] static core::Result<ExclusiveFileLock> Acquire(const std::filesystem::path& Path);
    // Refused while another holds it.
    [[nodiscard]] static core::Result<ExclusiveFileLock> TryAcquire(const std::filesystem::path& Path);

    ExclusiveFileLock(ExclusiveFileLock&& Other) noexcept;
    ExclusiveFileLock& operator=(ExclusiveFileLock&&) = delete;
    ExclusiveFileLock(const ExclusiveFileLock&) = delete;
    ExclusiveFileLock& operator=(const ExclusiveFileLock&) = delete;
    ~ExclusiveFileLock();

private:
    [[nodiscard]] static core::Result<ExclusiveFileLock> Open(const std::filesystem::path& Path, bool Wait);

    ExclusiveFileLock(void* InWindowsHandle, i32 InDescriptor) noexcept
        : WindowsHandle(InWindowsHandle)
        , Descriptor(InDescriptor) {}

    void* WindowsHandle = nullptr;
    i32 Descriptor = -1;
};

}  // namespace plana::platform
