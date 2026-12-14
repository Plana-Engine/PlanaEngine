#include "plana/platform/PakFile.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>

#include "plana/core/ByteIo.h"
#include "plana/platform/FileUtility.h"

namespace plana::platform {

namespace {

constexpr std::array<char, 8> PakMagic{'P', 'L', 'A', 'N', 'A', 'P', 'A', 'K'};
constexpr u32 PakVersion = 1;

struct PakHeader {
    std::array<char, 8> Magic = PakMagic;
    u32 Version = PakVersion;
    u32 FileCount = 0;
    u64 IndexOffsetBytes = 0;
};
static_assert(sizeof(PakHeader) == 24);

// Followed by PathBytes bytes of the UTF-8 'alias://path'.
struct PakIndexRecord {
    u64 OffsetBytes = 0;
    u64 SizeBytes = 0;
    u64 PathBytes = 0;
};
static_assert(sizeof(PakIndexRecord) == 24);

// Every regular file under Source.Directory as 'Alias://path' -> its physical path, added to OutFiles.
core::Result<void> CollectSourceFiles(
    const PakSource& Source,
    std::map<std::string, std::filesystem::path, std::less<>>& OutFiles
) {
    if (Source.Alias.empty() || Source.Alias.find_first_of(":/\\") != std::string::npos) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not a mount alias", Source.Alias));
    }
    std::error_code Ec;
    const std::filesystem::path Root = Utf8ToPath(Source.Directory);
    if (!std::filesystem::is_directory(Root, Ec)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not a folder", Source.Directory));
    }
    std::filesystem::recursive_directory_iterator It(Root, Ec);
    for (; !Ec && It != std::filesystem::recursive_directory_iterator(); It.increment(Ec)) {
        const std::string Relative = PathToUtf8(It->path().lexically_relative(Root));
        if (It.depth() == 0 && It->is_directory(Ec) && std::ranges::contains(Source.SkipFolders, Relative)) {
            It.disable_recursion_pending();
            continue;
        }
        if (!It->is_regular_file(Ec)) {
            continue;
        }
        std::string LogicalPath = Source.Alias + "://" + Relative;
        if (!OutFiles.emplace(LogicalPath, It->path()).second) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("two sources give '{}'", LogicalPath));
        }
    }
    if (Ec) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' cannot be listed", Source.Directory));
    }
    return {};
}

void AppendBytes(std::vector<u8>& Out, std::span<const u8> Bytes) {
    Out.insert(Out.end(), Bytes.begin(), Bytes.end());
}

}  // namespace

core::Result<void> WritePakFile(std::string_view PakPath, std::span<const PakSource> Sources) {
    std::map<std::string, std::filesystem::path, std::less<>> Files;
    for (const PakSource& Source : Sources) {
        if (core::Result<void> Collected = CollectSourceFiles(Source, Files); !Collected) {
            return Collected;
        }
    }

    std::vector<u8> Pak(sizeof(PakHeader));
    std::vector<PakIndexRecord> Records;
    Records.reserve(Files.size());
    for (const auto& [LogicalPath, Physical] : Files) {
        std::ifstream Stream(Physical, std::ios::binary | std::ios::ate);
        const std::streamsize Size = Stream.is_open() ? static_cast<std::streamsize>(Stream.tellg()) : -1;
        if (Size < 0) {
            return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' cannot be read", PathToUtf8(Physical)));
        }
        const usize Offset = Pak.size();
        Pak.resize(Offset + static_cast<usize>(Size));
        Stream.seekg(0, std::ios::beg);
        if (Size > 0 && !Stream.read(reinterpret_cast<char*>(Pak.data() + Offset), Size)) {
            return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' cannot be read", PathToUtf8(Physical)));
        }
        Records.push_back(
            {.OffsetBytes = Offset, .SizeBytes = static_cast<u64>(Size), .PathBytes = LogicalPath.size()}
        );
    }

    const PakHeader Header{.FileCount = static_cast<u32>(Records.size()), .IndexOffsetBytes = Pak.size()};
    core::WriteBytes(Pak, 0, core::BytesOf(Header));
    usize RecordIndex = 0;
    for (const auto& [LogicalPath, Physical] : Files) {
        AppendBytes(Pak, core::BytesOf(Records[RecordIndex++]));
        AppendBytes(Pak, core::TextBytes(LogicalPath));
    }
    return WriteFileAtomic(Utf8ToPath(PakPath), Pak);
}

core::Result<PakIndex> ReadPakIndex(std::string_view PakPath) {
    const auto Malformed = [PakPath](std::string_view What) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not a .pak: {}", PakPath, What));
    };
    std::ifstream Stream(Utf8ToPath(PakPath), std::ios::binary | std::ios::ate);
    const std::streamsize FileSize = Stream.is_open() ? static_cast<std::streamsize>(Stream.tellg()) : -1;
    if (FileSize < 0) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' cannot be opened", PakPath));
    }
    std::array<u8, sizeof(PakHeader)> HeaderBytes{};
    Stream.seekg(0, std::ios::beg);
    if (!Stream.read(reinterpret_cast<char*>(HeaderBytes.data()), HeaderBytes.size())) {
        return Malformed("shorter than its header");
    }
    const std::optional<PakHeader> Header = core::ReadPod<PakHeader>(HeaderBytes);
    if (!Header || Header->Magic != PakMagic) {
        return Malformed("wrong magic");
    }
    if (Header->Version != PakVersion) {
        return Malformed(std::format("version {} (this build reads {})", Header->Version, PakVersion));
    }
    const auto TotalBytes = static_cast<u64>(FileSize);
    if (Header->IndexOffsetBytes < sizeof(PakHeader) || Header->IndexOffsetBytes > TotalBytes) {
        return Malformed("index offset outside the file");
    }

    std::vector<u8> IndexBytes(static_cast<usize>(TotalBytes - Header->IndexOffsetBytes));
    Stream.seekg(static_cast<std::streamoff>(Header->IndexOffsetBytes), std::ios::beg);
    if (!IndexBytes.empty() &&
        !Stream.read(reinterpret_cast<char*>(IndexBytes.data()), static_cast<std::streamsize>(IndexBytes.size()))) {
        return Malformed("index cannot be read");
    }

    PakIndex Index;
    usize Cursor = 0;
    for (u32 FileNumber = 0; FileNumber < Header->FileCount; ++FileNumber) {
        const std::optional<PakIndexRecord> Record = core::ReadPod<PakIndexRecord>(IndexBytes, Cursor);
        Cursor += sizeof(PakIndexRecord);
        if (!Record || Record->PathBytes > IndexBytes.size() - std::min(Cursor, IndexBytes.size())) {
            return Malformed("index ends early");
        }
        // Data lies between the header and the index.
        if (Record->OffsetBytes < sizeof(PakHeader) || Record->OffsetBytes > Header->IndexOffsetBytes ||
            Record->SizeBytes > Header->IndexOffsetBytes - Record->OffsetBytes) {
            return Malformed("a file lies outside the data area");
        }
        std::string LogicalPath(core::AsText(std::span<const u8>(IndexBytes).subspan(Cursor, Record->PathBytes)));
        Cursor += Record->PathBytes;
        if (LogicalPath.find("://") == std::string::npos) {
            return Malformed(std::format("'{}' names no alias", LogicalPath));
        }
        const PakFileEntry Entry{.OffsetBytes = Record->OffsetBytes, .SizeBytes = Record->SizeBytes};
        if (!Index.Files.emplace(std::move(LogicalPath), Entry).second) {
            return Malformed("a path is listed twice");
        }
    }
    return Index;
}

}  // namespace plana::platform
