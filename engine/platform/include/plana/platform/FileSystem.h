#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

struct VfsConfig {
    std::string CustomContentRoot;
    std::string GameProjectName{};
    std::string GameContentRoot{};
    std::string CaptureDirectory{};
    std::string SaveDirectory{};
    bool AllowPhysicalPathFallback = true;
};

class VirtualFileSystem {
public:
    VirtualFileSystem();
    ~VirtualFileSystem();

    VirtualFileSystem(const VirtualFileSystem&) = delete;
    VirtualFileSystem& operator=(const VirtualFileSystem&) = delete;

    [[nodiscard]] static std::string GetExecutableDirectory();
    [[nodiscard]] static std::string GetUserDataDirectory(std::string_view AppFolderName);

    void Initialize(const VfsConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    void MountDirectory(
        std::string_view Alias,
        std::string_view PhysicalDirectory,
        i32 Priority = 0,
        bool Writable = false
    );

    [[nodiscard]] core::Result<void> MountPak(std::string_view PakFilePath, i32 Priority = 0);

    // Empty when the file is missing, and also when it exists only inside a .pak: a packed file has no path of its own.
    [[nodiscard]] std::string LooseFilePath(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] std::string MountedLooseFilePath(std::string_view LogicalPath) const;

    // The content path of a file named by its place on the disk: "game://scenes/arena.scene.json". Nothing when the
    // file is in no mounted folder. A path from outside (a dialog, a drop, a tool) is turned here before anything else
    // sees it.
    [[nodiscard]] std::optional<std::string> FindContentPath(std::string_view FilePath) const;

    [[nodiscard]] std::string ResolveWritePath(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] std::string ResolveMountedWritePath(std::string_view LogicalPath) const;

    [[nodiscard]] bool Exists(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] std::optional<u64> FindFileSizeBytes(std::string_view LogicalOrPhysicalPath) const;
    // Seconds since 1970-01-01 UTC.
    [[nodiscard]] std::optional<i64> FindWriteTimeUnixSec(std::string_view LogicalOrPhysicalPath) const;

    [[nodiscard]] std::vector<std::string> ListFiles(
        std::string_view LogicalDirectory,
        std::string_view SuffixFilter = {},
        bool Recursive = false
    ) const;

    [[nodiscard]] core::Result<std::string> ReadText(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] core::Result<core::Json> ReadJson(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] core::Result<std::vector<u8>> ReadBytes(std::string_view LogicalOrPhysicalPath) const;

    [[nodiscard]] core::Result<usize> ReadRange(
        std::string_view LogicalOrPhysicalPath,
        u64 OffsetBytes,
        usize SizeBytes,
        std::span<u8> OutBuffer
    ) const;

    core::Result<void> WriteTextAtomic(std::string_view LogicalOrPhysicalPath, std::string_view Text);
    core::Result<void> WriteBytesAtomic(std::string_view LogicalOrPhysicalPath, std::span<const u8> Bytes);
    // Only in a writable mount.
    core::Result<void> RemoveFile(std::string_view LogicalPath);

    [[nodiscard]] u64 GetWriteCount() const;
    // The files on disk written since GetWriteCount gave that number.
    [[nodiscard]] std::vector<std::string> ListFilesWrittenSince(u64 WriteCount) const;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
