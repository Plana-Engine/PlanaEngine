#pragma once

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
    u64 ContentHash = 0;
    u64 Revision = 0;
};

class FileWatcher {
public:
    FileWatcher();
    ~FileWatcher();

    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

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
