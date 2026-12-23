#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

inline constexpr std::string_view PackageDataFolderName = "Data";

struct PakSource {
    std::string Alias;
    std::string Directory;
    std::vector<std::string> SkipFolders{};
    std::set<std::string> SkipFiles{};  // relative to Directory, with '/'
};

// Physical files by logical path ("<Alias>://<path>").
using PakFileList = std::map<std::string, std::filesystem::path, std::less<>>;

// The files WritePakFile packs from Source.
[[nodiscard]] core::Result<PakFileList> ListPakFiles(const PakSource& Source);

[[nodiscard]] core::Result<void> WritePakFile(std::string_view PakPath, std::span<const PakSource> Sources);

struct PakFileEntry {
    u64 OffsetBytes = 0;
    u64 SizeBytes = 0;
};

struct PakIndex {
    std::map<std::string, PakFileEntry, std::less<>> Files;
};

[[nodiscard]] core::Result<PakIndex> ReadPakIndex(std::string_view PakPath);

}  // namespace plana::platform
