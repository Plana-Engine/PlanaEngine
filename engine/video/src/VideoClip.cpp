#include "plana/video/VideoClip.h"

#include <format>
#include <optional>
#include <utility>

#include "plana/core/ByteIo.h"

namespace plana::video {

namespace {

// nullptr when the chunk is not listed or runs past the end of the file.
[[nodiscard]] const asset::AssetChunkEntry* FindWholeChunk(
    const asset::AssetContainerDirectory& Directory,
    u32 ChunkId,
    usize FileBytes
) noexcept {
    const asset::AssetChunkEntry* const Chunk = asset::FindChunkEntry(Directory.Chunks, ChunkId);
    const bool Whole =
        Chunk != nullptr && Chunk->OffsetBytes <= FileBytes && Chunk->SizeBytes <= FileBytes - Chunk->OffsetBytes;
    return Whole ? Chunk : nullptr;
}

constexpr u32 MaxPictureSide = 8192;

[[nodiscard]] bool IsPictureSide(u32 Pixels) noexcept {
    return Pixels > 0u && Pixels % 2u == 0u && Pixels <= MaxPictureSide;
}

[[nodiscard]] core::Result<void> CheckFrames(
    std::span<const asset::VideoFrameBinaryDescription> Frames,
    u64 DataBytes
) {
    u64 PreviousTime = 0;
    for (usize Index = 0; Index < Frames.size(); ++Index) {
        const asset::VideoFrameBinaryDescription& Frame = Frames[Index];
        const bool InsideData =
            Frame.SizeBytes > 0u && Frame.OffsetBytes <= DataBytes && Frame.SizeBytes <= DataBytes - Frame.OffsetBytes;
        if (!InsideData || Frame.TimeMicroseconds < PreviousTime) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("cooked video frame {} is out of order or runs past the frame data", Index)
            );
        }
        PreviousTime = Frame.TimeMicroseconds;
    }
    return {};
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
    const usize FileBytes = ContainerBytes.size();
    const auto* const HeaderChunk = FindWholeChunk(*Directory, asset::ChunkVideoHeader, FileBytes);
    const auto* const FrameChunk = FindWholeChunk(*Directory, asset::ChunkVideoFrames, FileBytes);
    const auto* const DataChunk = FindWholeChunk(*Directory, asset::ChunkVideoData, FileBytes);
    const auto* const SoundChunk = FindWholeChunk(*Directory, asset::ChunkVideoSound, FileBytes);
    if (HeaderChunk == nullptr || FrameChunk == nullptr || DataChunk == nullptr || SoundChunk == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "cooked video is missing a chunk");
    }
    const std::optional<asset::VideoHeaderBinaryDescription> Header =
        core::ReadPod<asset::VideoHeaderBinaryDescription>(ContainerBytes, HeaderChunk->OffsetBytes);
    if (!Header || !IsPictureSide(Header->Width) || !IsPictureSide(Header->Height)) {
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
    if (const core::Result<void> Checked = CheckFrames(Clip.Frames, DataChunk->SizeBytes); !Checked) {
        return core::Fail(Checked.error());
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
