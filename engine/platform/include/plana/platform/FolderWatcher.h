#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <vector>

namespace plana::platform {

struct FolderChanges {
    // Written, added, renamed or removed. A written file is listed only once its writer has closed it.
    std::vector<std::filesystem::path> Files;
    // More changed than the operating system told: any file may have.
    bool AnyFile = false;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Files.empty() && !AnyFile;
    }
};

// The operating system tells it what changed, so asking every frame costs nothing and reads no file.
class FolderWatcher final {
public:
    FolderWatcher();
    ~FolderWatcher();

    FolderWatcher(const FolderWatcher&) = delete;
    FolderWatcher& operator=(const FolderWatcher&) = delete;

    // The folder with everything below it.
    void Watch(const std::filesystem::path& Folder);
    [[nodiscard]] bool IsWatching(const std::filesystem::path& File) const;
    void Clear();

    [[nodiscard]] FolderChanges TakeChanges();

private:
    struct WatchedFolder;
    std::vector<std::unique_ptr<WatchedFolder>> Folders;
    std::chrono::steady_clock::time_point LastLook;
};

}  // namespace plana::platform
