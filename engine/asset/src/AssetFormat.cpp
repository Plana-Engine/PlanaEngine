#include "plana/asset/AssetFormat.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <optional>

#include "plana/core/ByteIo.h"
#include "plana/core/EnumNames.h"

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
    constexpr u64 WordPrime = 0xC2B2AE3D27D4EB4FULL;
    constexpr u64 LanePrime = 0x9E3779B185EBCA87ULL;
    using Block = std::array<u64, 4>;

    Block Lanes{
        0x243F6A8885A308D3ULL ^ Bytes.size(),
        0x13198A2E03707344ULL,
        0xA4093822299F31D0ULL,
        0x082EFA98EC4E6C89ULL,
    };
    while (!Bytes.empty()) {
        Block Words{};
        const usize Size = std::min(Bytes.size(), sizeof(Words));
        std::memcpy(Words.data(), Bytes.data(), Size);
        for (usize Lane = 0; Lane < Lanes.size(); ++Lane) {
            Lanes[Lane] = std::rotl(Lanes[Lane] + Words[Lane] * WordPrime, 31) * LanePrime;
        }
        Bytes = Bytes.subspan(Size);
    }

    u64 High = 0;
    u64 Low = 0;
    for (const u64 Lane : Lanes) {
        High = MixAvalanche64(High ^ Lane);
        Low = MixAvalanche64((Low + Lane) * LanePrime);
    }
    if (High == 0 && Low == 0) {
        Low = 1;
    }
    return core::Uuid{High, Low};
}

u64 GetCookedMipBytes(CookedPixelFormat PixelFormat, u32 Width, u32 Height) noexcept {
    const u64 Texels = static_cast<u64>(Width) * Height;
    const u64 Blocks = ((static_cast<u64>(Width) + 3u) / 4u) * ((static_cast<u64>(Height) + 3u) / 4u);
    switch (PixelFormat) {
        case CookedPixelFormat::RGBA8Unorm:
        case CookedPixelFormat::RGBA8Srgb:
        case CookedPixelFormat::RG16Float:
            return Texels * 4u;
        case CookedPixelFormat::RGBA16Float:
            return Texels * 8u;
        case CookedPixelFormat::RGBA32Float:
            return Texels * 16u;
        case CookedPixelFormat::BC5Unorm:
        case CookedPixelFormat::BC7Unorm:
        case CookedPixelFormat::BC7Srgb:
            return Blocks * 16u;
        case CookedPixelFormat::Undefined:
            break;
    }
    return 0;
}

std::string_view GetMaterialTextureSlotName(MaterialTextureSlot Slot) noexcept {
    switch (Slot) {
        case MaterialTextureSlot::Albedo:
            return "albedo";
        case MaterialTextureSlot::Normal:
            return "normal";
        case MaterialTextureSlot::Orm:
            return "orm";
        case MaterialTextureSlot::Emissive:
            return "emissive";
        case MaterialTextureSlot::Custom:
            return "custom";
        case MaterialTextureSlot::CustomMask:
            return "custom_mask";
        case MaterialTextureSlot::Ramp:
            return "ramp";
        case MaterialTextureSlot::FaceSdf:
            return "face_sdf";
        case MaterialTextureSlot::MatCap:
            return "matcap";
        case MaterialTextureSlot::DetailNormal:
            return "detail_normal";
        case MaterialTextureSlot::ToonControl:
            return "toon_control";
    }
    return {};
}

std::string FourCCText(u32 FourCC) {
    std::string Text(4u, ' ');
    for (usize Index = 0; Index < Text.size(); ++Index) {
        Text[Index] = static_cast<char>((FourCC >> (8u * Index)) & 0xFFu);
    }
    return Text;
}

core::Result<SerializedAssetContainer> SerializeAssetContainer(
    AssetKind Kind,
    const core::Uuid& SourceHash,
    std::span<const AssetChunkWriteInput> Chunks
) {
    if (Kind == AssetKind::Unknown) {
        return core::Fail(core::ErrorCode::Internal, "an asset container needs a kind");
    }
    if (Chunks.size() > MaxAssetContainerChunks) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} chunks; a container holds at most {}", Chunks.size(), MaxAssetContainerChunks)
        );
    }
    SerializedAssetContainer Serialized;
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
    Serialized.Bytes.assign(static_cast<usize>(TotalBytes), 0u);

    AssetContainerHeader Header{};
    Header.Magic = AssetContainerMagic;
    Header.SchemaVersion = AssetSchemaVersion;
    Header.Kind = Kind;
    Header.ChunkCount = ChunkCount;
    Header.SourceHashHigh = SourceHash.High;
    Header.SourceHashLow = SourceHash.Low;
    Header.TotalFileBytes = TotalBytes;

    core::WriteBytes(Serialized.Bytes, sizeof(AssetContainerHeader), core::BytesOfArray(Directory));
    for (usize Index = 0; Index < Chunks.size(); ++Index) {
        core::WriteBytes(Serialized.Bytes, static_cast<usize>(Directory[Index].OffsetBytes), Chunks[Index].Payload);
    }

    AssetContainerHeader HashableHeader = Header;
    HashableHeader.SourceHashHigh = 0;
    HashableHeader.SourceHashLow = 0;
    core::WriteBytes(Serialized.Bytes, 0, core::BytesOf(HashableHeader));

    const core::Uuid ContentHash = ComputeContentHash128(Serialized.Bytes);
    Header.ContentHashHigh = ContentHash.High;
    Header.ContentHashLow = ContentHash.Low;
    core::WriteBytes(Serialized.Bytes, 0, core::BytesOf(Header));

    Serialized.ContentHash = ContentHash;
    return Serialized;
}

core::Result<AssetContainerDirectory> ParseAssetContainerDirectory(std::span<const u8> PrefixBytes) {
    const std::optional<AssetContainerHeader> ReadHeader = core::ReadPod<AssetContainerHeader>(PrefixBytes);
    if (!ReadHeader) {
        return core::Fail(core::ErrorCode::InvalidData, "shorter than a container header");
    }
    AssetContainerDirectory Directory{.Header = *ReadHeader, .Chunks = {}};
    const AssetContainerHeader& Header = Directory.Header;
    if (Header.Magic != AssetContainerMagic) {
        return core::Fail(core::ErrorCode::InvalidData, "not an asset container (wrong magic)");
    }
    if (Header.SchemaVersion != AssetSchemaVersion) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format("schema {}, this build reads {}; cook it again", Header.SchemaVersion, AssetSchemaVersion)
        );
    }
    if (Header.Kind == AssetKind::Unknown || Header.ChunkCount > MaxAssetContainerChunks) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("kind '{}' with {} chunks", core::EnumName(Header.Kind), Header.ChunkCount)
        );
    }

    const usize DirectoryBytes = static_cast<usize>(Header.ChunkCount) * sizeof(AssetChunkEntry);
    if (PrefixBytes.size() < sizeof(AssetContainerHeader) + DirectoryBytes ||
        Header.TotalFileBytes < sizeof(AssetContainerHeader) + DirectoryBytes ||
        !core::ReadPodArray(PrefixBytes.subspan(sizeof(AssetContainerHeader), DirectoryBytes), Directory.Chunks)) {
        return core::Fail(core::ErrorCode::InvalidData, "the chunk table is cut off");
    }

    for (const AssetChunkEntry& Entry : Directory.Chunks) {
        if (Entry.OffsetBytes > Header.TotalFileBytes ||
            Entry.SizeBytes > (Header.TotalFileBytes - Entry.OffsetBytes)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("chunk '{}' lies past the end of the container", FourCCText(Entry.ChunkId))
            );
        }
    }
    return Directory;
}

const AssetChunkEntry* FindChunkEntry(std::span<const AssetChunkEntry> Chunks, u32 ChunkId) noexcept {
    for (const AssetChunkEntry& Entry : Chunks) {
        if (Entry.ChunkId == ChunkId) {
            return &Entry;
        }
    }
    return nullptr;
}

std::span<const u8> FindChunkBytes(
    std::span<const u8> ContainerBytes,
    const AssetContainerDirectory& Directory,
    u32 ChunkId
) noexcept {
    const AssetChunkEntry* const Entry = FindChunkEntry(Directory.Chunks, ChunkId);
    if (Entry == nullptr || Entry->OffsetBytes > ContainerBytes.size() ||
        Entry->SizeBytes > ContainerBytes.size() - Entry->OffsetBytes) {
        return {};
    }
    return ContainerBytes.subspan(static_cast<usize>(Entry->OffsetBytes), static_cast<usize>(Entry->SizeBytes));
}

}  // namespace plana::asset
