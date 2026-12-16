#pragma once

// Decodes a VideoClip's AV1 frames with dav1d (its own worker threads, no frame delay) on the caller's thread.
// AdvanceTo decodes every frame up to a time and keeps the last picture as three tightly packed 8-bit planes
// (Y at full size, U and V at half width and height) that the overlay shader turns into RGB.

#include <memory>
#include <span>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/video/VideoClip.h"

namespace plana::video {

struct VideoPicture {
    u32 Width = 0;
    u32 Height = 0;
    std::span<const u8> Luma;
    std::span<const u8> ChromaBlue;
    std::span<const u8> ChromaRed;
};

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();

    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    // Clip must outlive the decoder.
    [[nodiscard]] core::Result<void> Open(const VideoClip& Clip);

    // Decodes the frames shown at or before TimeMicroseconds. True when the picture changed.
    [[nodiscard]] core::Result<bool> AdvanceTo(u64 TimeMicroseconds);

    // Back to before frame 0, for a looping video.
    void Restart();

    [[nodiscard]] bool HasPicture() const noexcept;
    [[nodiscard]] VideoPicture GetPicture() const noexcept;
    [[nodiscard]] usize GetNextFrameIndex() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::video
