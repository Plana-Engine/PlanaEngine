#include "plana/platform/FileWatcher.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <span>

#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"

namespace plana::platform {

namespace {

struct FileMetadata {
    std::filesystem::file_time_type WriteTime{};
    u64 SizeBytes = 0;

    [[nodiscard]] bool operator==(const FileMetadata&) const = default;
};

struct WatchedFile {
    std::string LogicalPath;
    std::filesystem::path PhysicalPath;
    FileMetadata LastMetadata;
    u64 LastContentHash = 0;
    u64 Revision = 0;
};

[[nodiscard]] std::optional<FileMetadata> ReadMetadata(const std::filesystem::path& Path) {
    std::error_code Ec;
    if (!std::filesystem::is_regular_file(Path, Ec)) {
        return std::nullopt;
    }
    const auto WriteTime = std::filesystem::last_write_time(Path, Ec);
    if (Ec) {
        return std::nullopt;
    }
    const std::uintmax_t SizeBytes = std::filesystem::file_size(Path, Ec);
    if (Ec) {
        return std::nullopt;
    }
    return FileMetadata{.WriteTime = WriteTime, .SizeBytes = SizeBytes};
}

[[nodiscard]] u64 HashContent(std::span<const u8> Content) {
    return core::HashString64(core::AsText(Content));
}

}  // namespace

struct FileWatcher::ImplState {
    std::vector<WatchedFile> Files;
    u64 TotalEventsEmitted = 0;
};

FileWatcher::FileWatcher()
    : Impl(std::make_unique<ImplState>()) {}

FileWatcher::~FileWatcher() = default;

core::Result<void> FileWatcher::WatchFile(std::string_view LogicalPath, std::string_view PhysicalPath) {
    if (LogicalPath.empty() || PhysicalPath.empty()) {
        return core::Fail(core::ErrorCode::Internal, "a watched file needs a logical and a physical path");
    }

    // The metadata is read first: a write that comes in between then still shows up as a change.
    const std::filesystem::path Target = Utf8ToPath(PhysicalPath);
    const std::optional<FileMetadata> Metadata = ReadMetadata(Target);
    if (!Metadata) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not a file", PhysicalPath));
    }
    const core::Result<std::vector<u8>> Content = ReadFileBytes(Target);
    if (!Content) {
        return core::Fail(Content.error());
    }

    auto Watched = std::ranges::find(Impl->Files, LogicalPath, &WatchedFile::LogicalPath);
    if (Watched == Impl->Files.end()) {
        Watched = Impl->Files.insert(Watched, WatchedFile{.LogicalPath = std::string(LogicalPath)});
    }
    Watched->PhysicalPath = Target;
    Watched->LastMetadata = *Metadata;
    Watched->LastContentHash = HashContent(*Content);
    return {};
}

bool FileWatcher::IsWatching(std::string_view LogicalPath) const {
    return std::ranges::contains(Impl->Files, LogicalPath, &WatchedFile::LogicalPath);
}

void FileWatcher::UnwatchFile(std::string_view LogicalPath) {
    std::erase_if(Impl->Files, [LogicalPath](const WatchedFile& File) {
        return File.LogicalPath == LogicalPath;
    });
}

void FileWatcher::Clear() {
    Impl->Files.clear();
}

usize FileWatcher::GetWatchedCount() const noexcept {
    return Impl->Files.size();
}

std::vector<WatchedFileEvent> FileWatcher::PollChanges(bool ForceContentRead) {
    std::vector<WatchedFileEvent> Events;
    for (WatchedFile& File : Impl->Files) {
        const std::optional<FileMetadata> Metadata = ReadMetadata(File.PhysicalPath);
        if (!Metadata || (*Metadata == File.LastMetadata && !ForceContentRead)) {
            continue;
        }
        const bool WriterHasOnlyTruncatedIt = Metadata->SizeBytes == 0 && File.LastMetadata.SizeBytes > 0;
        if (WriterHasOnlyTruncatedIt) {
            continue;
        }

        const core::Result<std::vector<u8>> Content = ReadFileBytes(File.PhysicalPath);
        if (!Content) {
            continue;
        }

        const u64 NewHash = HashContent(*Content);
        File.LastMetadata = *Metadata;
        if (NewHash == File.LastContentHash) {
            continue;
        }

        File.LastContentHash = NewHash;
        ++File.Revision;
        ++Impl->TotalEventsEmitted;

        Events.push_back(
            WatchedFileEvent{
                .LogicalPath = File.LogicalPath,
                .PhysicalPath = PathToUtf8(File.PhysicalPath),
                .Content = std::string(core::AsText(*Content)),
                .ContentHash = NewHash,
                .Revision = File.Revision,
            }
        );
    }

    return Events;
}

core::Json FileWatcher::Inspect() const {
    core::Json FilesJson = core::Json::MakeArray();
    for (const WatchedFile& File : Impl->Files) {
        FilesJson.PushBack({
            {"logical_path", File.LogicalPath},
            {"physical_path", PathToUtf8(File.PhysicalPath)},
            {"size_bytes", File.LastMetadata.SizeBytes},
            {"content_hash", File.LastContentHash},
            {"revision", File.Revision},
        });
    }

    return core::Json{
        {"subsystem", "plana::platform::FileWatcher"},
        {"watched_count", Impl->Files.size()},
        {"total_events_emitted", Impl->TotalEventsEmitted},
        {"files", std::move(FilesJson)},
    };
}

}  // namespace plana::platform
