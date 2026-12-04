#include "plana/asset/AssetFormat.h"

#include <cstring>

namespace plana::asset {

namespace {

constexpr u64 MixAvalanche64(u64 Value) noexcept {
    Value ^= Value >> 30u;
    Value *= 0xBF58476D1CE4E5B9ULL;
    Value ^= Value >> 27u;
    Value *= 0x94D049BB133111EBULL;
    Value ^= Value >> 31u;
    return Value;
}

constexpr u64 AlignUp16(u64 Value) noexcept {
    return (Value + 15ULL) & ~15ULL;
}

}  // namespace

core::Uuid ComputeContentHash128(std::span<const u8> Bytes) noexcept {
    constexpr u64 BasisA = 14695981039346656037ULL;
    constexpr u64 BasisB = 0x6C62272E07BB0142ULL;
    constexpr u64 PrimeA = 1099511628211ULL;
    constexpr u64 PrimeB = 0x00000100000001B3ULL;

    u64 LaneA = BasisA ^ static_cast<u64>(Bytes.size());
    u64 LaneB = BasisB ^ (static_cast<u64>(Bytes.size()) * 0x9E3779B97F4A7C15ULL);

    for (usize Index = 0; Index < Bytes.size(); ++Index) {
        const auto ByteValue = static_cast<u64>(Bytes[Index]);
        LaneA = (LaneA ^ ByteValue) * PrimeA;
        LaneB = (LaneB ^ (ByteValue + (Index & 0xFFu))) * PrimeB;
    }

    u64 High = MixAvalanche64(LaneA ^ (LaneB << 1u));
    u64 Low = MixAvalanche64(LaneB ^ (LaneA >> 1u));
    if (High == 0 && Low == 0) {
        Low = 1;
    }
    return core::Uuid{High, Low};
}

const char* AssetKindToString(AssetKind Kind) noexcept {
    switch (Kind) {
        case AssetKind::Mesh:
            return "Mesh";
        case AssetKind::Texture:
            return "Texture";
        case AssetKind::Material:
            return "Material";
        case AssetKind::Environment:
            return "Environment";
        case AssetKind::Skeleton:
            return "Skeleton";
        case AssetKind::Animation:
            return "Animation";
        case AssetKind::Audio:
            return "Audio";
        case AssetKind::Unknown:
        default:
            return "Unknown";
    }
}

const char* CookedPixelFormatToString(CookedPixelFormat PixelFormat) noexcept {
    switch (PixelFormat) {
        case CookedPixelFormat::RGBA8Unorm:
            return "RGBA8Unorm";
        case CookedPixelFormat::RGBA8Srgb:
            return "RGBA8Srgb";
        case CookedPixelFormat::RG16Float:
            return "RG16Float";
        case CookedPixelFormat::RGBA16Float:
            return "RGBA16Float";
        case CookedPixelFormat::RGBA32Float:
            return "RGBA32Float";
        case CookedPixelFormat::BC1Unorm:
            return "BC1Unorm";
        case CookedPixelFormat::BC1Srgb:
            return "BC1Srgb";
        case CookedPixelFormat::BC3Unorm:
            return "BC3Unorm";
        case CookedPixelFormat::BC3Srgb:
            return "BC3Srgb";
        case CookedPixelFormat::BC5Unorm:
            return "BC5Unorm";
        case CookedPixelFormat::BC7Unorm:
            return "BC7Unorm";
        case CookedPixelFormat::BC7Srgb:
            return "BC7Srgb";
        case CookedPixelFormat::Undefined:
        default:
            return "Undefined";
    }
}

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
        default:
            return 0;
    }
}

bool DecodeMaterialBinaryDescription(std::span<const u8> Payload, MaterialBinaryDescription& OutDescription) noexcept {
    if (Payload.size() < MaterialBinaryDescriptionMinBytes || Payload.size() > sizeof(MaterialBinaryDescription)) {
        return false;
    }
    MaterialBinaryDescription Decoded{};
    std::memcpy(&Decoded, Payload.data(), Payload.size());
    OutDescription = Decoded;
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

    if (!Directory.empty()) {
        std::memcpy(
            OutContainerBytes.data() + sizeof(AssetContainerHeader),
            Directory.data(),
            Directory.size() * sizeof(AssetChunkEntry)
        );
    }

    for (usize Index = 0; Index < Chunks.size(); ++Index) {
        const std::span<const u8> Payload = Chunks[Index].Payload;
        if (!Payload.empty()) {
            std::memcpy(OutContainerBytes.data() + Directory[Index].OffsetBytes, Payload.data(), Payload.size());
        }
    }

    // Compute deterministic 128-bit ContentHash over Kind + Directory + Payloads (excluding
    // SourceHash so identical content from moved paths still hashes identically).
    std::memcpy(OutContainerBytes.data(), &Header, sizeof(AssetContainerHeader));
    AssetContainerHeader HashableHeader = Header;
    HashableHeader.SourceHashHigh = 0;
    HashableHeader.SourceHashLow = 0;
    std::memcpy(OutContainerBytes.data(), &HashableHeader, sizeof(AssetContainerHeader));

    const core::Uuid ContentHash = ComputeContentHash128(OutContainerBytes);
    Header.ContentHashHigh = ContentHash.High;
    Header.ContentHashLow = ContentHash.Low;
    std::memcpy(OutContainerBytes.data(), &Header, sizeof(AssetContainerHeader));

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

    if (PrefixBytes.size() < sizeof(AssetContainerHeader)) {
        return false;
    }

    std::memcpy(&OutHeader, PrefixBytes.data(), sizeof(AssetContainerHeader));
    if (OutHeader.Magic != AssetContainerMagic || OutHeader.SchemaVersion != AssetSchemaVersion ||
        OutHeader.Kind == AssetKind::Unknown) {
        return false;
    }

    if (OutHeader.ChunkCount > 4096u) {
        return false;
    }

    const usize RequiredBytes =
        sizeof(AssetContainerHeader) + static_cast<usize>(OutHeader.ChunkCount) * sizeof(AssetChunkEntry);
    if (PrefixBytes.size() < RequiredBytes || OutHeader.TotalFileBytes < RequiredBytes) {
        return false;
    }

    OutChunks.resize(OutHeader.ChunkCount);
    if (OutHeader.ChunkCount > 0) {
        std::memcpy(
            OutChunks.data(),
            PrefixBytes.data() + sizeof(AssetContainerHeader),
            static_cast<usize>(OutHeader.ChunkCount) * sizeof(AssetChunkEntry)
        );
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
