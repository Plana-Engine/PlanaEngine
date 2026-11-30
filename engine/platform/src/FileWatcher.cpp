#include "plana/platform/FileWatcher.h"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

#include "plana/core/Uuid.h"

namespace plana::platform {

namespace {

std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8Str = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8Str.data()), U8Str.size()};
}

bool ReadWholeFile(const std::filesystem::path& Path, std::string& OutContent) {
    std::ifstream Stream(Path, std::ios::binary | std::ios::ate);
    if (!Stream.is_open()) {
        return false;
    }
    const std::streamsize Length = Stream.tellg();
    if (Length < 0) {
        return false;
    }
    OutContent.resize(static_cast<usize>(Length));
    Stream.seekg(0, std::ios::beg);
    if (Length > 0 && !Stream.read(OutContent.data(), Length)) {
        OutContent.clear();
        return false;
    }
    return true;
}

}  // namespace

struct WatchedSlot {
    std::string LogicalPath;
    std::filesystem::path PhysicalPath;
    std::filesystem::file_time_type LastWriteTime{};
    u64 LastFileSize = 0;
    u64 LastContentHash = 0;
    u64 Revision = 0;
};

struct FileWatcher::ImplState {
    std::vector<WatchedSlot> Slots;
    u64 TotalEventsEmitted = 0;
};

FileWatcher::FileWatcher()
    : Impl(std::make_unique<ImplState>()) {}

FileWatcher::~FileWatcher() = default;

bool FileWatcher::WatchFile(std::string_view LogicalPath, std::string_view PhysicalPath) {
    if (LogicalPath.empty() || PhysicalPath.empty()) {
        return false;
    }

    std::error_code Ec;
    const std::filesystem::path Target = Utf8ToPath(PhysicalPath);
    if (!std::filesystem::exists(Target, Ec) || std::filesystem::is_directory(Target, Ec)) {
        return false;
    }

    std::string InitialContent;
    if (!ReadWholeFile(Target, InitialContent)) {
        return false;
    }

    const auto WriteTime = std::filesystem::last_write_time(Target, Ec);
    const u64 SizeBytes = static_cast<u64>(InitialContent.size());
    const u64 Hash = core::HashString64(InitialContent);

    for (WatchedSlot& Existing : Impl->Slots) {
        if (Existing.LogicalPath == LogicalPath) {
            Existing.PhysicalPath = Target;
            Existing.LastWriteTime = WriteTime;
            Existing.LastFileSize = SizeBytes;
            Existing.LastContentHash = Hash;
            return true;
        }
    }

    Impl->Slots.push_back(
        WatchedSlot{
            .LogicalPath = std::string(LogicalPath),
            .PhysicalPath = Target,
            .LastWriteTime = WriteTime,
            .LastFileSize = SizeBytes,
            .LastContentHash = Hash,
            .Revision = 0,
        }
    );
    return true;
}

void FileWatcher::UnwatchFile(std::string_view LogicalPath) {
    std::erase_if(Impl->Slots, [LogicalPath](const WatchedSlot& Slot) {
        return Slot.LogicalPath == LogicalPath;
    });
}

void FileWatcher::Clear() {
    Impl->Slots.clear();
}

usize FileWatcher::GetWatchedCount() const noexcept {
    return Impl->Slots.size();
}

std::vector<WatchedFileEvent> FileWatcher::PollChanges(bool ForceContentRead) {
    std::vector<WatchedFileEvent> Events;
    std::error_code Ec;

    for (WatchedSlot& Slot : Impl->Slots) {
        if (!std::filesystem::exists(Slot.PhysicalPath, Ec)) {
            continue;
        }

        const auto CurrentWriteTime = std::filesystem::last_write_time(Slot.PhysicalPath, Ec);
        if (Ec) {
            Ec.clear();
            continue;
        }
        const u64 CurrentSize = std::filesystem::file_size(Slot.PhysicalPath, Ec);
        if (Ec) {
            Ec.clear();
            continue;
        }

        // Ignore zero-byte transient truncation while external editors save non-atomic files.
        if (CurrentSize == 0 && Slot.LastFileSize > 0) {
            continue;
        }

        const bool MetadataChanged = (CurrentWriteTime != Slot.LastWriteTime) || (CurrentSize != Slot.LastFileSize);
        if (!MetadataChanged && !ForceContentRead) {
            continue;
        }

        std::string Content;
        if (!ReadWholeFile(Slot.PhysicalPath, Content)) {
            continue;
        }

        const u64 NewHash = core::HashString64(Content);
        Slot.LastWriteTime = CurrentWriteTime;
        Slot.LastFileSize = CurrentSize;

        if (NewHash == Slot.LastContentHash) {
            continue;
        }

        Slot.LastContentHash = NewHash;
        ++Slot.Revision;
        ++Impl->TotalEventsEmitted;

        Events.push_back(
            WatchedFileEvent{
                .LogicalPath = Slot.LogicalPath,
                .PhysicalPath = PathToUtf8(Slot.PhysicalPath),
                .Content = std::move(Content),
                .ContentHash = NewHash,
                .Revision = Slot.Revision,
            }
        );
    }

    return Events;
}

nlohmann::json FileWatcher::Inspect() const {
    nlohmann::json Files = nlohmann::json::array();
    for (const WatchedSlot& Slot : Impl->Slots) {
        Files.push_back({
            {"logical_path", Slot.LogicalPath},
            {"physical_path", PathToUtf8(Slot.PhysicalPath)},
            {"size_bytes", Slot.LastFileSize},
            {"content_hash", Slot.LastContentHash},
            {"revision", Slot.Revision},
        });
    }

    return nlohmann::json{
        {"subsystem", "plana::platform::FileWatcher"},
        {"watched_count", Impl->Slots.size()},
        {"total_events_emitted", Impl->TotalEventsEmitted},
        {"files", std::move(Files)},
    };
}

}  // namespace plana::platform
