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
    // Active game project (games/<name>/): its content/ folder is mounted as 'game://', found next to the
    // executable ('<exe>/games/<name>/content') and in a source checkout ('<repo>/games/<name>/content').
    // Empty: no 'game' mount (engine-only executables such as plana.exe).
    std::string GameProjectName{};
    // Explicit 'game://' root that takes priority over the discovered ones (tests).
    std::string GameContentRoot{};
    // Writable 'captures' mount for screenshots (agent render_capture). Empty: '<repo>/scratch/captures'
    // when a source checkout is found above the executable, else '<executable dir>/captures'. A source
    // checkout also gets a read-only 'golden' mount on '<repo>/tests/golden'.
    std::string CaptureDirectory{};
    // Writable 'saves' mount for player save files (gameplay::GetSaveSlotPath). Empty: '<repo>/scratch/saves/<game>' when
    // a source checkout is found above the executable, else the player's data folder '<user data>/<game>/saves'
    // (%LOCALAPPDATA% on Windows, $XDG_DATA_HOME or ~/.local/share elsewhere), so a game installed in a read-only
    // folder still saves; <game> is GameProjectName, or "plana" without one.
    std::string SaveDirectory{};
    // Reads may use absolute paths and paths relative to the working directory; writes only absolute paths.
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

    [[nodiscard]] bool Initialize(const VfsConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] bool MountDirectory(
        std::string_view Alias,
        std::string_view PhysicalDirectory,
        i32 Priority = 0,
        bool Writable = false
    );

    // Mounts every file of a .pak (platform::WritePakFile) under the alias its paths name ('engine://x' reads from the
    // .pak's 'engine' files), read-only; mounts of the same alias are searched highest Priority first. Initialize
    // mounts each '<executable dir>/*.pak' at priority 55. False (logged) when the .pak cannot be read.
    [[nodiscard]] bool MountPak(std::string_view PakFilePath, i32 Priority = 0);

    // The loose file a path names; empty for a file inside a .pak, which has no path of its own (read it with Read*).
    [[nodiscard]] std::string ResolveReadPath(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] std::string ResolveWritePath(std::string_view LogicalOrPhysicalPath) const;

    // Strict variants for untrusted callers (agent RPC): only paths inside a mounted alias resolve
    // ('alias://sub'; '/alias/sub' and 'alias/sub' for non-content mounts such as 'cooked'). Absolute, drive, UNC and
    // CWD-relative physical paths and '..' escapes return an empty string regardless of
    // VfsConfig::AllowPhysicalPathFallback.
    [[nodiscard]] std::string ResolveMountedReadPath(std::string_view LogicalPath) const;
    [[nodiscard]] std::string ResolveMountedWritePath(std::string_view LogicalPath) const;

    [[nodiscard]] bool Exists(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] bool GetFileSize(std::string_view LogicalOrPhysicalPath, u64& OutSizeBytes) const;

    // Enumerates sorted, deduplicated logical file paths under a mounted directory (e.g. "engine://scenes"),
    // optionally filtered by filename suffix (e.g. ".scene.json"). Recursive also walks subdirectories
    // (symlinked directories are not followed). The directory needs an 'alias://' prefix and results keep it:
    // "engine://scenes" yields "engine://scenes/<subdir>/x.scene.json". A prefix-less directory lists nothing.
    [[nodiscard]] std::vector<std::string> ListFiles(
        std::string_view LogicalDirectory,
        std::string_view SuffixFilter = {},
        bool Recursive = false
    ) const;

    [[nodiscard]] bool ReadText(std::string_view LogicalOrPhysicalPath, std::string& OutText) const;
    [[nodiscard]] bool ReadBytes(std::string_view LogicalOrPhysicalPath, std::vector<u8>& OutBytes) const;

    // Reads a byte sub-range [OffsetBytes, OffsetBytes + SizeBytes) without loading the full file.
    [[nodiscard]] bool ReadRange(
        std::string_view LogicalOrPhysicalPath,
        u64 OffsetBytes,
        usize SizeBytes,
        std::span<u8> OutBuffer,
        usize& OutBytesRead
    ) const;

    // Writes land only in a writable mount ('engine://x', 'game://x', 'cooked/x') or, with
    // AllowPhysicalPathFallback, at an absolute path. A relative path that names no mount is refused
    // (core::ErrorCode::Refused), never written relative to the working directory.
    core::Result<void> WriteTextAtomic(std::string_view LogicalOrPhysicalPath, std::string_view Text);
    core::Result<void> WriteBytesAtomic(std::string_view LogicalOrPhysicalPath, std::span<const u8> Bytes);

    [[nodiscard]] core::Json Inspect() const;

private:
    [[nodiscard]] std::string ResolveWritePathImpl(std::string_view LogicalOrPhysicalPath, bool AllowPhysical) const;

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
