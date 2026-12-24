#include "Mp4Metadata.h"

#include <array>
#include <format>
#include <fstream>
#include <ios>
#include <limits>
#include <span>

#include "plana/core/ByteIo.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"

namespace plana::agent {

namespace {

// A box starts with its size (4 bytes, big endian, itself included) and its type; a `uuid` box names its owner next.
constexpr usize BoxHeadBytes = 8;
constexpr usize OwnerBytes = 16;
constexpr usize MetadataHeadBytes = BoxHeadBytes + OwnerBytes;

[[nodiscard]] std::string MakeOwner() {
    std::string Owner(render::CaptureMetadataPngKey);
    Owner.resize(OwnerBytes, '\0');
    return Owner;
}

[[nodiscard]] u64 ReadBigEndianU64(std::span<const u8> Bytes, usize Offset) noexcept {
    const u64 High = core::ReadBigEndianU32(Bytes, Offset).value_or(0u);
    return (High << 32u) | core::ReadBigEndianU32(Bytes, Offset + 4u).value_or(0u);
}

}  // namespace

core::Result<void> AppendMp4CaptureMetadata(const std::filesystem::path& File, std::string_view Text) {
    if (Text.size() > std::numeric_limits<u32>::max() - MetadataHeadBytes) {
        return core::Fail(core::ErrorCode::InvalidData, "the capture metadata is over 4 GiB");
    }
    const u32 Size = static_cast<u32>(MetadataHeadBytes + Text.size());
    std::string Box;
    Box.reserve(Size);
    for (const u32 Shift : {24u, 16u, 8u, 0u}) {
        Box.push_back(static_cast<char>((Size >> Shift) & 0xFFu));
    }
    Box += "uuid";
    Box += MakeOwner();
    Box += Text;
    std::ofstream Out(File, std::ios::binary | std::ios::app);
    Out.write(Box.data(), static_cast<std::streamsize>(Box.size()));
    Out.close();
    if (!Out) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}': the capture metadata could not be added", platform::PathToUtf8(File))
        );
    }
    return {};
}

core::Result<std::string> ReadMp4CaptureMetadata(const std::filesystem::path& File) {
    const std::string Name = platform::PathToUtf8(File);
    std::error_code Error;
    const u64 FileSize = std::filesystem::file_size(File, Error);
    std::ifstream In(File, std::ios::binary);
    if (Error || !In) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be read", Name));
    }
    for (u64 Offset = 0; Offset + BoxHeadBytes <= FileSize;) {
        std::array<u8, MetadataHeadBytes> Head{};
        In.clear();
        In.seekg(static_cast<std::streamoff>(Offset));
        In.read(reinterpret_cast<char*>(Head.data()), static_cast<std::streamsize>(Head.size()));
        const std::string_view HeadText = core::AsText(Head);
        u64 Size = core::ReadBigEndianU32(Head).value_or(0u);
        if (Size == 1u) {
            // A box over 4 GiB has its size after the type.
            Size = ReadBigEndianU64(Head, BoxHeadBytes);
        }
        if (Size == 0u) {
            break;
        }
        if (Size < BoxHeadBytes || Size > FileSize - Offset) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not a whole MP4 file", Name));
        }
        if (Size >= MetadataHeadBytes && HeadText.substr(4, 4) == "uuid" &&
            HeadText.substr(BoxHeadBytes) == MakeOwner()) {
            std::string Text(static_cast<usize>(Size - MetadataHeadBytes), '\0');
            In.clear();
            In.seekg(static_cast<std::streamoff>(Offset + MetadataHeadBytes));
            if (!In.read(Text.data(), static_cast<std::streamsize>(Text.size()))) {
                return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be read", Name));
            }
            return Text;
        }
        Offset += Size;
    }
    return core::Fail(core::ErrorCode::NotFound, std::format("'{}' has no capture metadata", Name));
}

}  // namespace plana::agent
