#include "plana/video/VideoClip.h"

#include <format>
#include <optional>
#include <utility>

#include "plana/core/ByteIo.h"

namespace plana::video {

namespace {

[[nodiscard]] bool FitsIn(const asset::AssetChunkEntry& Chunk, usize TotalBytes) noexcept {
    return Chunk.OffsetBytes <= TotalBytes && Chunk.SizeBytes <= TotalBytes - Chunk.OffsetBytes;
}

}  // namespace

core::Result<VideoClip> VideoClip::Read(std::vector<u8> ContainerBytes) {
    const core::Result<asset::AssetContainerDirectory> Directory = asset::ParseAssetContainerDirectory(ContainerBytes);
    if (!Directory) {
        return core::Fail(Directory.error().WithContext("not a cooked video"));
    }
    if (Directory->Header.Kind != asset::AssetKind::Video) {
        return core::Fail(core::ErrorCode::InvalidData, "not a cooked video");
    }
    const std::vector<asset::AssetChunkEntry>& Chunks = Directory->Chunks;
    const asset::AssetChunkEntry* const HeaderChunk = asset::FindChunkEntry(Chunks, asset::ChunkVideoHeader);
    const asset::AssetChunkEntry* const FrameChunk = asset::FindChunkEntry(Chunks, asset::ChunkVideoFrames);
    const asset::AssetChunkEntry* const DataChunk = asset::FindChunkEntry(Chunks, asset::ChunkVideoData);
    const asset::AssetChunkEntry* const SoundChunk = asset::FindChunkEntry(Chunks, asset::ChunkVideoSound);
    if (HeaderChunk == nullptr || FrameChunk == nullptr || DataChunk == nullptr || SoundChunk == nullptr ||
        !FitsIn(*HeaderChunk, ContainerBytes.size()) || !FitsIn(*FrameChunk, ContainerBytes.size()) ||
        !FitsIn(*DataChunk, ContainerBytes.size()) || !FitsIn(*SoundChunk, ContainerBytes.size())) {
        return core::Fail(core::ErrorCode::InvalidData, "cooked video is missing a chunk");
    }
    const std::optional<asset::VideoHeaderBinaryDescription> Header =
        core::ReadPod<asset::VideoHeaderBinaryDescription>(ContainerBytes, HeaderChunk->OffsetBytes);
    constexpr u32 MaxPictureSide = 8192;
    if (!Header || Header->Width == 0u || Header->Height == 0u || Header->Width % 2u != 0u ||
        Header->Height % 2u != 0u || Header->Width > MaxPictureSide || Header->Height > MaxPictureSide) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("cooked video needs an even picture size up to {0}x{0}", MaxPictureSide)
        );
    }
    VideoClip Clip;
    if (FrameChunk->Param0 == 0u ||
        !core::ReadPodArray(ContainerBytes, FrameChunk->OffsetBytes, FrameChunk->Param0, Clip.Frames)) {
        return core::Fail(core::ErrorCode::InvalidData, "cooked video frame table is empty or cut short");
    }
    u64 PreviousTime = 0;
    for (usize Index = 0; Index < Clip.Frames.size(); ++Index) {
        const asset::VideoFrameBinaryDescription& Frame = Clip.Frames[Index];
        if (Frame.SizeBytes == 0u || Frame.OffsetBytes > DataChunk->SizeBytes ||
            Frame.SizeBytes > DataChunk->SizeBytes - Frame.OffsetBytes || Frame.TimeMicroseconds < PreviousTime) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("cooked video frame {} is out of order or runs past the frame data", Index)
            );
        }
        PreviousTime = Frame.TimeMicroseconds;
    }
    Clip.Header = *Header;
    Clip.DataOffset = DataChunk->OffsetBytes;
    Clip.SoundOffset = SoundChunk->OffsetBytes;
    Clip.SoundSize = SoundChunk->SizeBytes;
    Clip.Bytes = std::move(ContainerBytes);
    return Clip;
}

std::span<const u8> VideoClip::GetFrameBytes(usize FrameIndex) const noexcept {
    const asset::VideoFrameBinaryDescription& Frame = Frames[FrameIndex];
    return std::span<const u8>(Bytes).subspan(DataOffset + Frame.OffsetBytes, Frame.SizeBytes);
}

std::span<const u8> VideoClip::GetSoundBytes() const noexcept {
    return std::span<const u8>(Bytes).subspan(SoundOffset, SoundSize);
}

}  // namespace plana::video
