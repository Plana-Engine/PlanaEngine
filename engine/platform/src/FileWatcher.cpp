#include "plana/platform/FileWatcher.h"

#include <filesystem>
#include <format>
#include <fstream>

#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"

namespace plana::platform {

namespace {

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

core::Result<void> FileWatcher::WatchFile(std::string_view LogicalPath, std::string_view PhysicalPath) {
    if (LogicalPath.empty() || PhysicalPath.empty()) {
        return core::Fail(core::ErrorCode::Internal, "a watched file needs a logical and a physical path");
    }

    std::error_code Ec;
    const std::filesystem::path Target = Utf8ToPath(PhysicalPath);
    if (!std::filesystem::is_regular_file(Target, Ec)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not a file", PhysicalPath));
    }

    std::string InitialContent;
    if (!ReadWholeFile(Target, InitialContent)) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be read", PhysicalPath));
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
            return {};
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
    return {};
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

core::Json FileWatcher::Inspect() const {
    core::Json Files = core::Json::MakeArray();
    for (const WatchedSlot& Slot : Impl->Slots) {
        Files.PushBack({
            {"logical_path", Slot.LogicalPath},
            {"physical_path", PathToUtf8(Slot.PhysicalPath)},
            {"size_bytes", Slot.LastFileSize},
            {"content_hash", Slot.LastContentHash},
            {"revision", Slot.Revision},
        });
    }

    return core::Json{
        {"subsystem", "plana::platform::FileWatcher"},
        {"watched_count", Impl->Slots.size()},
        {"total_events_emitted", Impl->TotalEventsEmitted},
        {"files", std::move(Files)},
    };
}

}  // namespace plana::platform
