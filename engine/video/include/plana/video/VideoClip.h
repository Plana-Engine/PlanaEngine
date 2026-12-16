#pragma once

// A cooked video (AssetKind::Video, layout next to VideoHeaderBinaryDescription in plana/asset/AssetFormat.h) read
// from memory: the AV1 frames VideoDecoder decodes and the .paudio sound the runtime plays as an audio stream.

#include <span>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::video {

class VideoClip {
public:
    [[nodiscard]] static core::Result<VideoClip> Read(std::vector<u8> ContainerBytes);

    [[nodiscard]] const asset::VideoHeaderBinaryDescription& GetHeader() const noexcept {
        return Header;
    }
    [[nodiscard]] std::span<const asset::VideoFrameBinaryDescription> GetFrames() const noexcept {
        return Frames;
    }
    [[nodiscard]] std::span<const u8> GetFrameBytes(usize FrameIndex) const noexcept;
    [[nodiscard]] std::span<const u8> GetSoundBytes() const noexcept;

private:
    std::vector<u8> Bytes;
    asset::VideoHeaderBinaryDescription Header{};
    std::vector<asset::VideoFrameBinaryDescription> Frames;
    u64 DataOffset = 0;
    u64 SoundOffset = 0;
    u64 SoundSize = 0;
};

}  // namespace plana::video
