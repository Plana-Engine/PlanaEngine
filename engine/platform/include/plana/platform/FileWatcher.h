#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

struct WatchedFileEvent {
    std::string LogicalPath;
    std::string PhysicalPath;
    std::string Content;
    u64 Revision = 0;
    // The file is gone; there is no content. It is told once, and again with its content when the file is back.
    bool Removed = false;
};

class FileWatcher {
public:
    FileWatcher();
    ~FileWatcher();

    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

    // One watch for all files below, instead of one for the folder of each file.
    void WatchFolder(const std::filesystem::path& Folder);
    [[nodiscard]] core::Result<void> WatchFile(std::string_view LogicalPath, std::string_view PhysicalPath);
    [[nodiscard]] bool IsWatching(std::string_view LogicalPath) const;
    void UnwatchFile(std::string_view LogicalPath);
    void Clear();

    [[nodiscard]] usize GetWatchedCount() const noexcept;

    [[nodiscard]] std::vector<WatchedFileEvent> PollChanges(bool ForceContentRead = false);

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
