#include "plana/platform/FileUtility.h"

#include <atomic>
#include <format>
#include <fstream>
#include <utility>

#include "plana/platform/Process.h"

#if defined(_WIN32)
#include <Windows.h>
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

}  // namespace

std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8String = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8String.data()), U8String.size()};
}

core::Result<void> WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes) {
    std::error_code Ec;
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }

    const u64 Sequence = TemporaryFileCounter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path TemporaryPath = TargetPath;
    // The process id keeps two engines that write the same file at once (the shared shader cache) off one temporary.
    TemporaryPath += std::format(".tmp.{}.{}", GetCurrentProcessIdentifier(), Sequence);
    {
        std::ofstream Out(TemporaryPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("'{}' cannot be created", PathToUtf8(TemporaryPath))
            );
        }
        if (!Bytes.empty()) {
            Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        }
        Out.flush();
        if (!Out.good()) {
            Out.close();
            std::filesystem::remove(TemporaryPath, Ec);
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("'{}' could not be written", PathToUtf8(TemporaryPath))
            );
        }
    }

    std::filesystem::rename(TemporaryPath, TargetPath, Ec);
    if (Ec) {
        std::filesystem::remove(TargetPath, Ec);
        Ec.clear();
        std::filesystem::rename(TemporaryPath, TargetPath, Ec);
        if (Ec) {
            const std::string Reason = Ec.message();
            std::filesystem::remove(TemporaryPath, Ec);
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("'{}' cannot be replaced: {}", PathToUtf8(TargetPath), Reason)
            );
        }
    }
    return {};
}

ExclusiveFileLock::ExclusiveFileLock(ExclusiveFileLock&& Other) noexcept
    : NativeHandle(std::exchange(Other.NativeHandle, -1)) {}

#if defined(_WIN32)

core::Result<ExclusiveFileLock> ExclusiveFileLock::TryAcquire(const std::filesystem::path& Path) {
    std::error_code Ignored;
    std::filesystem::create_directories(Path.parent_path(), Ignored);
    // No sharing: a second open of the file fails until this handle closes.
    HANDLE File = CreateFileW(
        Path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (File == INVALID_HANDLE_VALUE) {
        const DWORD Error = GetLastError();
        if (Error == ERROR_SHARING_VIOLATION) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("'{}' is held by another process", PathToUtf8(Path))
            );
        }
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' cannot be opened (error {})", PathToUtf8(Path), Error)
        );
    }
    return ExclusiveFileLock(reinterpret_cast<std::intptr_t>(File));
}

ExclusiveFileLock::~ExclusiveFileLock() {
    if (NativeHandle != -1) {
        CloseHandle(reinterpret_cast<HANDLE>(NativeHandle));
    }
}

#else

core::Result<ExclusiveFileLock> ExclusiveFileLock::TryAcquire(const std::filesystem::path& Path) {
    std::error_code Ignored;
    std::filesystem::create_directories(Path.parent_path(), Ignored);
    const i32 Descriptor = open(Path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (Descriptor < 0) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' cannot be opened: {}", PathToUtf8(Path), std::strerror(errno))
        );
    }
    if (flock(Descriptor, LOCK_EX | LOCK_NB) != 0) {
        const i32 Error = errno;
        close(Descriptor);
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
    return ExclusiveFileLock(Descriptor);
}

ExclusiveFileLock::~ExclusiveFileLock() {
    if (NativeHandle != -1) {
        close(static_cast<i32>(NativeHandle));
    }
}

#endif

}  // namespace plana::platform
