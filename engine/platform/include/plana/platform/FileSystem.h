#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::platform {

struct VfsConfig {
    std::string CustomContentRoot;
    bool AllowPhysicalPathFallback = true;
};

// Instance-owned Virtual FileSystem isolating logical content/shader/cooked paths from CWD and
// preparing for transparent .pak archive mounting in PLANA_SHIPPING builds.
// Read operations (Exists, GetFileSize, ReadText, ReadBytes, ReadRange) are thread-safe for
// concurrent JobSystem async asset streaming.
class VirtualFileSystem {
public:
    VirtualFileSystem();
    ~VirtualFileSystem();

    VirtualFileSystem(const VirtualFileSystem&) = delete;
    VirtualFileSystem& operator=(const VirtualFileSystem&) = delete;

    [[nodiscard]] static std::string GetExecutableDirectory();

    bool Initialize(const VfsConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    bool MountDirectory(std::string_view Alias, std::string_view PhysicalDir, i32 Priority = 0, bool Writable = false);

    [[nodiscard]] std::string ResolveReadPath(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] std::string ResolveWritePath(std::string_view LogicalOrPhysicalPath) const;

    [[nodiscard]] bool Exists(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] bool GetFileSize(std::string_view LogicalOrPhysicalPath, u64& OutSizeBytes) const;

    // Enumerates sorted, deduplicated logical file paths under a mounted directory (e.g. "scenes"),
    // optionally filtered by filename suffix (e.g. ".scene.json"). Recursive also walks subdirectories
    // (symlinked directories are not followed) and returns paths like "scenes/<subdir>/x.scene.json".
    [[nodiscard]] std::vector<std::string> ListFiles(
        std::string_view LogicalDir,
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

    [[nodiscard]] bool WriteTextAtomic(std::string_view LogicalOrPhysicalPath, std::string_view Text);
    [[nodiscard]] bool WriteBytesAtomic(std::string_view LogicalOrPhysicalPath, std::span<const u8> Bytes);

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
