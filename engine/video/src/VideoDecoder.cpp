#include "plana/video/VideoDecoder.h"

#include <dav1d/dav1d.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <vector>

namespace plana::video {

namespace {

void KeepClipBytes(const uint8_t* /*Buffer*/, void* /*Cookie*/) {}

struct PlaneBuffer {
    std::vector<u8> Pixels;

    void CopyFrom(const void* Source, ptrdiff_t Stride, u32 Width, u32 Height) {
        Pixels.resize(static_cast<usize>(Width) * Height);
        const auto* Row = static_cast<const u8*>(Source);
        for (u32 Y = 0; Y < Height; ++Y) {
            std::memcpy(
                Pixels.data() + (static_cast<usize>(Y) * Width),
                Row + (static_cast<ptrdiff_t>(Y) * Stride),
                Width
            );
        }
    }
};

}  // namespace

struct VideoDecoder::Impl {
    const VideoClip* Clip = nullptr;
    Dav1dContext* Context = nullptr;
    usize NextFrame = 0;
    u32 Width = 0;
    u32 Height = 0;
    PlaneBuffer Luma;
    PlaneBuffer ChromaBlue;
    PlaneBuffer ChromaRed;

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() {
        if (Context != nullptr) {
            dav1d_close(&Context);
        }
    }

    [[nodiscard]] core::Result<void> KeepPicture(Dav1dPicture& Picture) {
        const auto PictureWidth = static_cast<u32>(Picture.p.w);
        const auto PictureHeight = static_cast<u32>(Picture.p.h);
        if (Picture.p.layout != DAV1D_PIXEL_LAYOUT_I420 || Picture.p.bpc != 8 ||
            PictureWidth != Clip->GetHeader().Width || PictureHeight != Clip->GetHeader().Height) {
            dav1d_picture_unref(&Picture);
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "video picture is not the clip's {}x{} 8-bit 4:2:0 ({}x{}, {} bits)",
                    Clip->GetHeader().Width,
                    Clip->GetHeader().Height,
                    PictureWidth,
                    PictureHeight,
                    Picture.p.bpc
                )
            );
        }
        Luma.CopyFrom(Picture.data[0], Picture.stride[0], PictureWidth, PictureHeight);
        ChromaBlue.CopyFrom(Picture.data[1], Picture.stride[1], PictureWidth / 2u, PictureHeight / 2u);
        ChromaRed.CopyFrom(Picture.data[2], Picture.stride[1], PictureWidth / 2u, PictureHeight / 2u);
        Width = PictureWidth;
        Height = PictureHeight;
        dav1d_picture_unref(&Picture);
        return {};
    }

    // Sends one temporal unit and takes the picture it shows. False when it showed none.
    [[nodiscard]] core::Result<bool> DecodeFrame(usize FrameIndex, bool Keep) {
        const std::span<const u8> Bytes = Clip->GetFrameBytes(FrameIndex);
        Dav1dData Data{};
        if (dav1d_data_wrap(&Data, Bytes.data(), Bytes.size(), &KeepClipBytes, nullptr) < 0) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("video frame {} could not be wrapped", FrameIndex)
            );
        }
        bool Shown = false;
        while (Data.sz > 0u) {
            const i32 Sent = dav1d_send_data(Context, &Data);
            if (Sent < 0 && Sent != DAV1D_ERR(EAGAIN)) {
                dav1d_data_unref(&Data);
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("video frame {} does not decode", FrameIndex)
                );
            }
            if (core::Result<bool> Taken = TakePicture(FrameIndex, Keep); !Taken) {
                dav1d_data_unref(&Data);
                return Taken;
            } else {
                Shown = Shown || *Taken;
            }
        }
        if (core::Result<bool> Taken = TakePicture(FrameIndex, Keep); !Taken) {
            return Taken;
        } else {
            return Shown || *Taken;
        }
    }

    [[nodiscard]] core::Result<bool> TakePicture(usize FrameIndex, bool Keep) {
        Dav1dPicture Picture{};
        const i32 Got = dav1d_get_picture(Context, &Picture);
        if (Got == DAV1D_ERR(EAGAIN)) {
            return false;
        }
        if (Got < 0) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("video frame {} does not decode", FrameIndex));
        }
        if (!Keep) {
            dav1d_picture_unref(&Picture);
            return true;
        }
        if (core::Result<void> Kept = KeepPicture(Picture); !Kept) {
            return core::Fail(Kept.error());
        }
        return true;
    }
};

VideoDecoder::VideoDecoder()
    : Self(std::make_unique<Impl>()) {}

VideoDecoder::~VideoDecoder() = default;

core::Result<void> VideoDecoder::Open(const VideoClip& Clip) {
    Self = std::make_unique<Impl>();
    Dav1dSettings Settings{};
    dav1d_default_settings(&Settings);
    // One frame in, one picture out: frame threading would hold pictures back.
    Settings.max_frame_delay = 1;
    // A stream claiming a bigger picture than the clip's header is refused before dav1d allocates for it.
    Settings.frame_size_limit = Clip.GetHeader().Width * Clip.GetHeader().Height;
    if (dav1d_open(&Self->Context, &Settings) < 0) {
        return core::Fail(core::ErrorCode::Unsupported, "the AV1 decoder did not start");
    }
    Self->Clip = &Clip;
    return {};
}

core::Result<bool> VideoDecoder::AdvanceTo(u64 TimeMicroseconds) {
    if (Self->Context == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the video decoder is not open");
    }
    const std::span<const asset::VideoFrameBinaryDescription> Frames = Self->Clip->GetFrames();
    usize Last = Self->NextFrame;
    while (Last < Frames.size() && Frames[Last].TimeMicroseconds <= TimeMicroseconds) {
        ++Last;
    }
    bool Changed = false;
    for (; Self->NextFrame < Last; ++Self->NextFrame) {
        // Only the last picture is shown: earlier ones are decoded (later frames refer to them) and dropped.
        const core::Result<bool> Shown = Self->DecodeFrame(Self->NextFrame, Self->NextFrame + 1u == Last);
        if (!Shown) {
            return Shown;
        }
        Changed = Changed || (*Shown && Self->NextFrame + 1u == Last);
    }
    return Changed;
}

void VideoDecoder::Restart() {
    if (Self->Context != nullptr) {
        dav1d_flush(Self->Context);
    }
    Self->NextFrame = 0;
}

bool VideoDecoder::HasPicture() const noexcept {
    return Self->Width != 0u;
}

VideoPicture VideoDecoder::GetPicture() const noexcept {
    return VideoPicture{
        .Width = Self->Width,
        .Height = Self->Height,
        .Luma = Self->Luma.Pixels,
        .ChromaBlue = Self->ChromaBlue.Pixels,
        .ChromaRed = Self->ChromaRed.Pixels,
    };
}

usize VideoDecoder::GetNextFrameIndex() const noexcept {
    return Self->NextFrame;
}

}  // namespace plana::video
