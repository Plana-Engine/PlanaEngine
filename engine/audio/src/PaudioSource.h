#pragma once

// A miniaudio data source that plays a cooked .paudio (Raw Opus) container from memory. It decodes
// synchronously on the mixing thread (no job threads). A seek resets the Opus decoder, starts decoding
// PreRollMs before the target and drops the frames before it, so the samples after a seek depend only
// on the target frame.

#include <miniaudio.h>

#include <span>
#include <string>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

struct OpusDecoder;

namespace plana::audio {

// True when Bytes start with the .passet container magic.
[[nodiscard]] bool IsAssetContainer(std::span<const u8> Bytes) noexcept;

struct PaudioSource {
    // Must stay the first member: miniaudio treats a pointer to this struct as an ma_data_source.
    ma_data_source_base Base{};
    std::vector<u8> ContainerBytes;
    OpusDecoder* Decoder = nullptr;
    u32 Channels = 0;
    u32 FramesPerPacket = 0;
    u32 PreSkip = 0;
    u32 PreRollFrames = 0;
    u64 TotalFrames = 0;
    // Offset of each packet's payload (after its u16 length) inside ContainerBytes, plus its byte length.
    std::vector<u64> PacketOffsets;
    std::vector<u16> PacketSizes;
    // Output frame of the next frame Read delivers.
    u64 Cursor = 0;
    // Next packet to decode and the output frame its first sample maps to (may be negative while pre-skip and
    // pre-roll frames are being dropped).
    u32 NextPacket = 0;
    i64 NextPacketOutputFrame = 0;
    // Decoded frames not yet delivered: Pending[PendingOffset * Channels ..] start at output frame Cursor.
    std::vector<f32> Pending;
    u32 PendingOffset = 0;
    u32 PendingCount = 0;

    PaudioSource() = default;
    PaudioSource(const PaudioSource&) = delete;
    PaudioSource& operator=(const PaudioSource&) = delete;
    PaudioSource(PaudioSource&&) = delete;
    PaudioSource& operator=(PaudioSource&&) = delete;
    ~PaudioSource();
};

// Parses and validates the container, creates the Opus decoder and positions the source at frame 0.
[[nodiscard]] core::Result<void> InitializePaudioSource(std::vector<u8> ContainerBytes, PaudioSource& OutSource);

}  // namespace plana::audio
