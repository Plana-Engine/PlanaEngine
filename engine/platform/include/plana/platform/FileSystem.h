#pragma once

#include <memory>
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

    [[nodiscard]] bool Initialize(const VfsConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] bool MountDirectory(
        std::string_view Alias,
        std::string_view PhysicalDirectory,
        i32 Priority = 0,
        bool Writable = false
    );

    [[nodiscard]] core::Result<void> MountPak(std::string_view PakFilePath, i32 Priority = 0);

    [[nodiscard]] std::string ResolveReadPath(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] std::string ResolveWritePath(std::string_view LogicalOrPhysicalPath) const;

    [[nodiscard]] std::string ResolveMountedReadPath(std::string_view LogicalPath) const;
    [[nodiscard]] std::string ResolveMountedWritePath(std::string_view LogicalPath) const;

    [[nodiscard]] bool Exists(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] bool GetFileSize(std::string_view LogicalOrPhysicalPath, u64& OutSizeBytes) const;

    [[nodiscard]] std::vector<std::string> ListFiles(
        std::string_view LogicalDirectory,
        std::string_view SuffixFilter = {},
        bool Recursive = false
    ) const;

    [[nodiscard]] core::Result<std::string> ReadText(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] core::Result<std::vector<u8>> ReadBytes(std::string_view LogicalOrPhysicalPath) const;

    [[nodiscard]] core::Result<usize> ReadRange(
        std::string_view LogicalOrPhysicalPath,
        u64 OffsetBytes,
        usize SizeBytes,
        std::span<u8> OutBuffer
    ) const;

    core::Result<void> WriteTextAtomic(std::string_view LogicalOrPhysicalPath, std::string_view Text);
    core::Result<void> WriteBytesAtomic(std::string_view LogicalOrPhysicalPath, std::span<const u8> Bytes);

    [[nodiscard]] core::Json Inspect() const;

private:
    [[nodiscard]] std::string ResolveWritePathImpl(std::string_view LogicalOrPhysicalPath, bool AllowPhysical) const;

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
