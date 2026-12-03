#include "plana/platform/FileUtil.h"

#include <atomic>
#include <fstream>

namespace plana::platform {

namespace {

std::atomic<u64> TempFileCounter{1};

}  // namespace

std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8Str = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8Str.data()), U8Str.size()};
}

bool WriteFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes) {
    std::error_code Ec;
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }

    const u64 Seq = TempFileCounter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path TempPath = TargetPath;
    TempPath += ".tmp." + std::to_string(Seq);
    {
        std::ofstream Out(TempPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            return false;
        }
        if (!Bytes.empty()) {
            Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        }
        Out.flush();
        if (!Out.good()) {
            Out.close();
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }

    std::filesystem::rename(TempPath, TargetPath, Ec);
    if (Ec) {
        std::filesystem::remove(TargetPath, Ec);
        Ec.clear();
        std::filesystem::rename(TempPath, TargetPath, Ec);
        if (Ec) {
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }
    return true;
}

}  // namespace plana::platform
