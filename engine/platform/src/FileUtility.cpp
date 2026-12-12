#include "plana/platform/FileUtility.h"

#include <atomic>
#include <format>
#include <fstream>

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
    TemporaryPath += ".tmp." + std::to_string(Sequence);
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

}  // namespace plana::platform
