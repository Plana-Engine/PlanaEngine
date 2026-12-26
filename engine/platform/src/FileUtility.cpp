#include "plana/platform/FileUtility.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>

#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>

#include <thread>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

namespace plana::platform {

namespace {

std::atomic<u64> TemporaryFileCounter{1};

// The target is never removed first, so a failure leaves the old file as it was.
[[nodiscard]] std::error_code MoveOverTarget(
    const std::filesystem::path& NewFile,
    const std::filesystem::path& Target
) {
    std::error_code Ec;
    std::filesystem::rename(NewFile, Target, Ec);
#if defined(_WIN32)
    // A virus scanner or indexer can hold a file that was just written for a moment.
    constexpr i32 MaxRetries = 10;
    std::error_code Ignored;
    const bool IsFolder = std::filesystem::is_directory(Target, Ignored);
    for (i32 Retry = 0; Ec && Retry < MaxRetries && !IsFolder; ++Retry) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::filesystem::rename(NewFile, Target, Ec);
    }
#endif
    return Ec;
}

std::tm ToLocalTime(std::time_t Time) {
    std::tm Local{};
#if defined(_WIN32)
    localtime_s(&Local, &Time);
#else
    localtime_r(&Time, &Local);
#endif
    return Local;
}

}  // namespace

std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8String = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8String.data()), U8String.size()};
}

std::string LocalTimeStampForFileName() {
    const std::tm Local = ToLocalTime(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    return std::format(
        "{:04}{:02}{:02}_{:02}{:02}{:02}",
        Local.tm_year + 1900,
        Local.tm_mon + 1,
        Local.tm_mday,
        Local.tm_hour,
        Local.tm_min,
        Local.tm_sec
    );
}

std::string ShowLocalTimeOfDay(u64 UnixNs) {
    const std::tm Local = ToLocalTime(static_cast<std::time_t>(UnixNs / 1'000'000'000u));
    return std::format("{:02}:{:02}:{:02}", Local.tm_hour, Local.tm_min, Local.tm_sec);
}

std::optional<FileStamp> ReadFileStamp(const std::filesystem::directory_entry& Entry) {
    std::error_code Ec;
    if (!Entry.is_regular_file(Ec)) {
        return std::nullopt;
    }
    const auto WriteTime = Entry.last_write_time(Ec);
    if (Ec) {
        return std::nullopt;
    }
    const std::uintmax_t SizeBytes = Entry.file_size(Ec);
    if (Ec) {
        return std::nullopt;
    }
    return FileStamp{.WriteTime = WriteTime, .SizeBytes = SizeBytes};
}

std::optional<FileStamp> ReadFileStamp(const std::filesystem::path& Path) {
    std::error_code Ec;
    const std::filesystem::directory_entry Entry(Path, Ec);
    return Ec ? std::nullopt : ReadFileStamp(Entry);
}

namespace {

template <typename ContentType>
core::Result<ContentType> ReadWholeFile(const std::filesystem::path& Path) {
    // On Linux a folder opens like a file and reports a huge size.
    std::error_code Ec;
    std::ifstream Stream;
    if (!std::filesystem::is_directory(Path, Ec)) {
        Stream.open(Path, std::ios::binary | std::ios::ate);
    }
    if (!std::filesystem::exists(Path, Ec) && !Ec) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' cannot be opened", PathToUtf8(Path)));
    }
    const std::streamoff Length = Stream.is_open() ? static_cast<std::streamoff>(Stream.tellg()) : -1;
    if (Length < 0) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' cannot be opened", PathToUtf8(Path)));
    }
    ContentType Bytes(static_cast<usize>(Length), typename ContentType::value_type{});
    Stream.seekg(0, std::ios::beg);
    if (!Bytes.empty() && !Stream.read(reinterpret_cast<char*>(Bytes.data()), Length)) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be read", PathToUtf8(Path)));
    }
    return Bytes;
}

}  // namespace

core::Result<std::vector<u8>> ReadFileBytes(const std::filesystem::path& Path) {
    return ReadWholeFile<std::vector<u8>>(Path);
}

core::Result<std::string> ReadFileText(const std::filesystem::path& Path) {
    return ReadWholeFile<std::string>(Path);
}

core::Result<core::Json> ReadJsonFile(const std::filesystem::path& Path) {
    const core::Result<std::string> Text = ReadFileText(Path);
    if (!Text) {
        return core::Fail(Text.error());
    }
    core::Result<core::Json> Parsed = core::Json::Parse(*Text);
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error().WithContext(PathToUtf8(Path)));
    }
    return Parsed;
}

core::Result<void> WriteFileAtomic(
    const std::filesystem::path& TargetPath,
    std::span<const u8> Bytes,
    FileReaders Readers
) {
    std::error_code Ec;
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }

    const u64 Sequence = TemporaryFileCounter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path TemporaryPath = TargetPath;
    TemporaryPath += std::format(".tmp.{}.{}", GetCurrentProcessIdentifier(), Sequence);
    {
        std::ofstream Out(TemporaryPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("'{}' cannot be created", PathToUtf8(TemporaryPath))
            );
        }
        std::error_code Unprotected;
        if (Readers == FileReaders::Owner) {
            using std::filesystem::perms;
            std::filesystem::permissions(TemporaryPath, perms::owner_read | perms::owner_write, Unprotected);
        }
        if (!Unprotected && !Bytes.empty()) {
            Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        }
        Out.flush();
        if (Unprotected || !Out.good()) {
            Out.close();
            std::filesystem::remove(TemporaryPath, Ec);
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("'{}' could not be written", PathToUtf8(TemporaryPath))
            );
        }
    }

    if (const std::error_code Failed = MoveOverTarget(TemporaryPath, TargetPath)) {
        std::filesystem::remove(TemporaryPath, Ec);
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' cannot be replaced: {}", PathToUtf8(TargetPath), Failed.message())
        );
    }
    return {};
}

core::Result<void> AppendToFile(const std::filesystem::path& TargetPath, std::span<const u8> Bytes) {
    std::ofstream Out(TargetPath, std::ios::binary | std::ios::app);
    Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
    Out.close();
    if (!Out) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be written", PathToUtf8(TargetPath)));
    }
    return {};
}

ExclusiveFileLock::ExclusiveFileLock(ExclusiveFileLock&& Other) noexcept
    : WindowsHandle(std::exchange(Other.WindowsHandle, nullptr))
    , Descriptor(std::exchange(Other.Descriptor, -1)) {}

core::Result<ExclusiveFileLock> ExclusiveFileLock::Acquire(const std::filesystem::path& Path) {
    return Open(Path, true);
}

core::Result<ExclusiveFileLock> ExclusiveFileLock::TryAcquire(const std::filesystem::path& Path) {
    return Open(Path, false);
}

#if defined(_WIN32)

core::Result<ExclusiveFileLock> ExclusiveFileLock::Open(const std::filesystem::path& Path, bool Wait) {
    std::error_code Ignored;
    std::filesystem::create_directories(Path.parent_path(), Ignored);
    HANDLE File = CreateFileW(
        Path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (File == INVALID_HANDLE_VALUE) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' cannot be opened (error {})", PathToUtf8(Path), GetLastError())
        );
    }
    OVERLAPPED FirstByte{};
    const DWORD Flags = LOCKFILE_EXCLUSIVE_LOCK | (Wait ? 0u : LOCKFILE_FAIL_IMMEDIATELY);
    if (LockFileEx(File, Flags, 0, 1, 0, &FirstByte) == FALSE) {
        const DWORD Error = GetLastError();
        CloseHandle(File);
        if (Error == ERROR_LOCK_VIOLATION) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("'{}' is held by another process", PathToUtf8(Path))
            );
        }
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' cannot be locked (error {})", PathToUtf8(Path), Error)
        );
    }
    return ExclusiveFileLock(File, -1);
}

ExclusiveFileLock::~ExclusiveFileLock() {
    if (WindowsHandle != nullptr) {
        CloseHandle(WindowsHandle);
    }
}

#else

core::Result<ExclusiveFileLock> ExclusiveFileLock::Open(const std::filesystem::path& Path, bool Wait) {
    std::error_code Ignored;
    std::filesystem::create_directories(Path.parent_path(), Ignored);
    const i32 File = open(Path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (File < 0) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' cannot be opened: {}", PathToUtf8(Path), std::strerror(errno))
        );
    }
    i32 Locked = 0;
    do {
        Locked = flock(File, Wait ? LOCK_EX : LOCK_EX | LOCK_NB);
    } while (Locked != 0 && errno == EINTR);
    if (Locked != 0) {
        const i32 Error = errno;
        close(File);
        if (Error == EWOULDBLOCK) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("'{}' is held by another process", PathToUtf8(Path))
            );
        }
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' cannot be locked: {}", PathToUtf8(Path), std::strerror(Error))
        );
    }
    return ExclusiveFileLock(nullptr, File);
}

ExclusiveFileLock::~ExclusiveFileLock() {
    if (Descriptor != -1) {
        close(Descriptor);
    }
}

#endif

}  // namespace plana::platform
