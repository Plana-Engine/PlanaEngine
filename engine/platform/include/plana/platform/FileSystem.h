#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::platform {

struct VfsConfig {
    std::string CustomContentRoot;
    bool AllowPhysicalPathFallback = true;
};

// Instance-owned Virtual FileSystem isolating logical content/shader paths from CWD and preparing
// for transparent .pak archive mounting in PLANA_SHIPPING builds.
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

    bool MountDirectory(std::string_view Alias, std::string_view PhysicalDir, i32 Priority = 0,
                        bool Writable = false);

    [[nodiscard]] std::string ResolveReadPath(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] std::string ResolveWritePath(std::string_view LogicalOrPhysicalPath) const;

    [[nodiscard]] bool Exists(std::string_view LogicalOrPhysicalPath) const;
    [[nodiscard]] bool ReadText(std::string_view LogicalOrPhysicalPath, std::string& OutText) const;
    [[nodiscard]] bool ReadBytes(std::string_view LogicalOrPhysicalPath,
                                 std::vector<u8>& OutBytes) const;
    [[nodiscard]] bool WriteTextAtomic(std::string_view LogicalOrPhysicalPath,
                                       std::string_view Text);

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
