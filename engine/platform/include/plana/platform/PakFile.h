#pragma once

#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

// The folder beside a packaged game's executable that holds everything else of the package: its .pak files, which
// VirtualFileSystem mounts from there, and the license notices (plana_cooker --package).
inline constexpr std::string_view PackageDataFolderName = "Data";

struct PakSource {
    std::string Alias;
    std::string Directory;
    std::vector<std::string> SkipFolders{};
};

// Writes every file of Sources into one .pak at PakPath (atomic: readers never see a partial file). Fails when a
// folder is missing or unreadable, or when two sources give the same logical path.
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
