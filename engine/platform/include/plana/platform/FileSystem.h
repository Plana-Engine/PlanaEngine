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
    // Writable 'save' mount for player save files (gameplay::GetSaveSlotPath). Empty: '<repo>/scratch/saves/<game>'
    // when a source checkout is found above the executable, else the player's data folder '<user data>/<game>/saves'
    // (%LOCALAPPDATA% on Windows, $XDG_DATA_HOME or ~/.local/share elsewhere), so a game installed in a read-only
    // folder still saves; <game> is GameProjectName, or "plana" without one.
    std::string SaveDirectory{};
    bool AllowPhysicalPathFallback = true;
};

// Instance-owned Virtual FileSystem isolating logical content/shader/cooked paths from CWD; a mount is a folder or a
// .pak (MountPak), read through the same logical paths. Content file paths always name
// their root: 'engine://' is the root content/ folder and 'game://' the active game project's
// games/<name>/content/ folder. A relative path without a prefix never reaches a content root: a read takes it
// as a working-directory path when AllowPhysicalPathFallback is on (and logs once when nothing is there), a write
// refuses it.
// Read operations (Exists, GetFileSize, ReadText, ReadBytes, ReadRange) are thread-safe for
// concurrent JobSystem async asset streaming.
class VirtualFileSystem {
public:
    VirtualFileSystem();
    ~VirtualFileSystem();

    VirtualFileSystem(const VirtualFileSystem&) = delete;
    VirtualFileSystem& operator=(const VirtualFileSystem&) = delete;

    [[nodiscard]] static std::string GetExecutableDirectory();
    // The player's per-user folder of one program: '<%LOCALAPPDATA% on Windows, $XDG_DATA_HOME or ~/.local/share
    // elsewhere>/<AppFolderName>', where saves and crash reports go (an install folder may not be writable). Empty
    // when the environment names no such folder.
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

    // Reads up to SizeBytes from OffsetBytes into OutBuffer; the value is how many bytes were read (fewer at the end of
    // the file).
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
