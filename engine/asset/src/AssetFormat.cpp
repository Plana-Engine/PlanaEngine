#include "plana/asset/AssetFormat.h"

#include <array>
#include <bit>
#include <optional>

#include "plana/core/ByteIo.h"
#include "plana/core/ContentHash.h"

namespace plana::asset {

namespace {

constexpr u64 AlignUp16(u64 Value) noexcept {
    return (Value + 15ULL) & ~15ULL;
}

}  // namespace

u32 GetCookedBytesPerPixel(CookedPixelFormat PixelFormat) noexcept {
    switch (PixelFormat) {
        case CookedPixelFormat::RGBA8Unorm:
        case CookedPixelFormat::RGBA8Srgb:
        case CookedPixelFormat::RG16Float:
            return 4;
        case CookedPixelFormat::RGBA16Float:
            return 8;
        case CookedPixelFormat::RGBA32Float:
            return 16;
        case CookedPixelFormat::Undefined:
        case CookedPixelFormat::BC1Unorm:
        case CookedPixelFormat::BC1Srgb:
        case CookedPixelFormat::BC3Unorm:
        case CookedPixelFormat::BC3Srgb:
        case CookedPixelFormat::BC5Unorm:
        case CookedPixelFormat::BC7Unorm:
        case CookedPixelFormat::BC7Srgb:
            break;
    }
    return 0;
}

bool DecodeMaterialBinaryDescription(std::span<const u8> Payload, MaterialBinaryDescription& OutDescription) noexcept {
    if (Payload.size() < MaterialBinaryDescriptionMinBytes || Payload.size() > sizeof(MaterialBinaryDescription)) {
        return false;
    }
    // Older, shorter payloads leave the fields added since at their defaults.
    auto Padded = std::bit_cast<std::array<u8, sizeof(MaterialBinaryDescription)>>(MaterialBinaryDescription{});
    core::WriteBytes(Padded, 0, Payload);
    OutDescription = std::bit_cast<MaterialBinaryDescription>(Padded);
    return true;
}

bool SerializeAssetContainer(
    AssetKind Kind,
    const core::Uuid& SourceHash,
    std::span<const AssetChunkWriteInput> Chunks,
    std::vector<u8>& OutContainerBytes,
    core::Uuid* OutContentHash
) {
    OutContainerBytes.clear();
    if (Kind == AssetKind::Unknown || Chunks.size() > 4096u) {
        return false;
    }

    const auto ChunkCount = static_cast<u32>(Chunks.size());
    const u64 DirectoryBytes = static_cast<u64>(ChunkCount) * sizeof(AssetChunkEntry);
    u64 RunningOffset = AlignUp16(sizeof(AssetContainerHeader) + DirectoryBytes);

    std::vector<AssetChunkEntry> Directory;
    Directory.reserve(Chunks.size());

    for (const AssetChunkWriteInput& Input : Chunks) {
        RunningOffset = AlignUp16(RunningOffset);
        Directory.push_back(
            AssetChunkEntry{
                .ChunkId = Input.ChunkId,
                .Flags = Input.Flags,
                .OffsetBytes = RunningOffset,
                .SizeBytes = static_cast<u64>(Input.Payload.size()),
                .Param0 = Input.Param0,
                .Param1 = Input.Param1,
            }
        );
        RunningOffset += static_cast<u64>(Input.Payload.size());
    }

    const u64 TotalBytes = AlignUp16(RunningOffset);
    OutContainerBytes.assign(static_cast<usize>(TotalBytes), 0u);

    AssetContainerHeader Header{};
    Header.Magic = AssetContainerMagic;
    Header.SchemaVersion = AssetSchemaVersion;
    Header.Kind = Kind;
    Header.ChunkCount = ChunkCount;
    Header.SourceHashHigh = SourceHash.High;
    Header.SourceHashLow = SourceHash.Low;
    Header.TotalFileBytes = TotalBytes;

    core::WriteBytes(OutContainerBytes, sizeof(AssetContainerHeader), core::BytesOfArray(Directory));
    for (usize Index = 0; Index < Chunks.size(); ++Index) {
        core::WriteBytes(OutContainerBytes, static_cast<usize>(Directory[Index].OffsetBytes), Chunks[Index].Payload);
    }

    // Compute deterministic 128-bit ContentHash over Kind + Directory + Payloads (excluding
    // SourceHash so identical content from moved paths still hashes identically).
    AssetContainerHeader HashableHeader = Header;
    HashableHeader.SourceHashHigh = 0;
    HashableHeader.SourceHashLow = 0;
    core::WriteBytes(OutContainerBytes, 0, core::BytesOf(HashableHeader));

    const core::Uuid ContentHash = core::ComputeContentHash128(OutContainerBytes);
    Header.ContentHashHigh = ContentHash.High;
    Header.ContentHashLow = ContentHash.Low;
    core::WriteBytes(OutContainerBytes, 0, core::BytesOf(Header));

    if (OutContentHash != nullptr) {
        *OutContentHash = ContentHash;
    }
    return true;
}

bool ParseAssetContainerDirectory(
    std::span<const u8> PrefixBytes,
    AssetContainerHeader& OutHeader,
    std::vector<AssetChunkEntry>& OutChunks
) {
    OutHeader = AssetContainerHeader{};
    OutChunks.clear();

    const std::optional<AssetContainerHeader> ReadHeader = core::ReadPod<AssetContainerHeader>(PrefixBytes);
    if (!ReadHeader) {
        return false;
    }
    OutHeader = *ReadHeader;
    if (OutHeader.Magic != AssetContainerMagic || OutHeader.SchemaVersion != AssetSchemaVersion ||
        OutHeader.Kind == AssetKind::Unknown) {
        return false;
    }

    if (OutHeader.ChunkCount > 4096u) {
        return false;
    }

    const usize DirectoryBytes = static_cast<usize>(OutHeader.ChunkCount) * sizeof(AssetChunkEntry);
    if (PrefixBytes.size() < sizeof(AssetContainerHeader) + DirectoryBytes ||
        OutHeader.TotalFileBytes < sizeof(AssetContainerHeader) + DirectoryBytes ||
        !core::ReadPodArray(PrefixBytes.subspan(sizeof(AssetContainerHeader), DirectoryBytes), OutChunks)) {
        OutChunks.clear();
        return false;
    }

    for (const AssetChunkEntry& Entry : OutChunks) {
        if (Entry.OffsetBytes > OutHeader.TotalFileBytes ||
            Entry.SizeBytes > (OutHeader.TotalFileBytes - Entry.OffsetBytes)) {
            OutChunks.clear();
            return false;
        }
    }

    return true;
}

const AssetChunkEntry* FindChunkEntry(
    std::span<const AssetChunkEntry> Chunks,
    u32 ChunkId,
    u32 OptionalParam0
) noexcept {
    for (const AssetChunkEntry& Entry : Chunks) {
        if (Entry.ChunkId == ChunkId && (OptionalParam0 == 0xFFFFFFFFu || Entry.Param0 == OptionalParam0)) {
            return &Entry;
        }
    }
    return nullptr;
}

}  // namespace plana::asset
