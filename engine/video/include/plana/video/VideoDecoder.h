#pragma once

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

    [[nodiscard]] core::Result<void> Open(const VideoClip& Clip);

    [[nodiscard]] core::Result<bool> AdvanceTo(u64 TimeMicroseconds);

    void Restart();

    [[nodiscard]] bool HasPicture() const noexcept;
    [[nodiscard]] VideoPicture GetPicture() const noexcept;
    [[nodiscard]] usize GetNextFrameIndex() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> Self;
};

}  // namespace plana::video
