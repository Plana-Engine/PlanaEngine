#pragma once

#include <filesystem>
#include <span>
#include <string>

#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::cli {

// Offline movie output (`plana --write-movie <DIR>`): the runtime steps on its deterministic clock (one fixed tick per
// frame, never real time), every rendered frame is read back and saved as a PNG, and the audio the ticks mix is saved
// beside it, so picture and sound line up exactly whatever the machine's speed. scripts/encode_movie.py turns the
// folder into an MP4 with ffmpeg. Details: ARCHITECTURE 3.6 (Offline Movie Output).
//
// Folder contents: frame_000000.png ... (one per written frame, capture metadata in the first), audio.wav (16-bit PCM,
// engine sample rate and channels, exactly as long as the frames) and movie.json (frame rate, counts, size).

// Frames written when --frames is not given: 15 s at the 60 Hz tick.
inline constexpr u64 DefaultMovieFrames = 900;

struct MovieWriteOptions {
    // Created when missing; refused when it already holds files, so frames of two runs never mix.
    std::filesystem::path Directory;
    // Frames saved to the folder.
    u64 Frames = DefaultMovieFrames;
    // Frames simulated and rendered first but not saved (exposure and history settle); their audio is dropped too.
    u64 WarmupFrames = 0;
};

struct MovieWriteResult {
    bool Ok = false;
    std::string ErrorMessage;
    u64 FramesWritten = 0;
    u64 AudioFramesWritten = 0;
};

// Needs an initialized runtime with graphics active, the Headless mode and the deterministic clock, and
// RuntimeConfig::EnableFrameReadback (else every frame would render twice).
[[nodiscard]] MovieWriteResult WriteMovie(runtime::Runtime& EngineRuntime, const MovieWriteOptions& Options);

// Writes interleaved float samples (clamped to [-1, 1]) as a 16-bit PCM WAV file.
[[nodiscard]] bool WriteWavPcm16(
    const std::filesystem::path& FilePath,
    std::span<const f32> InterleavedSamples,
    u32 Channels,
    u32 SampleRate
);

}  // namespace plana::cli
