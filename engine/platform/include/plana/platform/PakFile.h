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

// A .pak holds many files in one file, each under its mount alias and its path below that mount
// ('engine://scenes/a.scene.json', 'cooked://<hash>.passet'), so a packaged game reads the same logical paths as a
// source checkout (VirtualFileSystem::MountPak). Files are stored uncompressed, so a range read is one seek into the
// .pak. Layout, in the machine's byte order: a 24-byte header (magic "PLANAPAK", version, file count, index offset),
// the files' bytes one after another, then the index: per file its offset, size and logical path.

// One folder to pack: every file under Directory goes in as 'Alias://<path below Directory>'.
struct PakSource {
    std::string Alias;
    std::string Directory;
    // Folders directly under Directory left out (e.g. 'local' and 'cooked' of a content root).
    std::vector<std::string> SkipFolders{};
};

// Writes every file of Sources into one .pak at PakPath (atomic: readers never see a partial file). Fails when a
// folder is missing or unreadable, or when two sources give the same logical path.
[[nodiscard]] core::Result<void> WritePakFile(std::string_view PakPath, std::span<const PakSource> Sources);

struct PakFileEntry {
    u64 OffsetBytes = 0;
    u64 SizeBytes = 0;
};

// The index of one .pak: 'alias://path' -> where its bytes are in the .pak.
struct PakIndex {
    std::map<std::string, PakFileEntry, std::less<>> Files;
};

// Reads and checks the index of the .pak at PakPath (magic, version, every file inside the data area, no duplicate).
[[nodiscard]] core::Result<PakIndex> ReadPakIndex(std::string_view PakPath);

}  // namespace plana::platform
