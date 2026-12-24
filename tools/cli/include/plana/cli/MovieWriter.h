#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::cli {

// Offline movie output (`plana --write-movie <DIR>`): the runtime steps on its deterministic clock (one fixed tick per
// frame, or a virtual display rate with --frame-rate whose frames blend between ticks; never real time), every rendered
// frame is read back and saved as a PNG, and the audio the ticks mix is saved beside it, so picture and sound line up
// exactly whatever the machine's speed. scripts/capture/encode_movie.py turns the folder into an MP4 with ffmpeg.
// Details: ARCHITECTURE 3.7 (Offline Movie Output).
//
// Folder contents: frame_000000.png ... (one per written frame, capture metadata in the first), audio.wav (16-bit PCM,
// engine sample rate and channels, exactly as long as the frames) and movie.json (frame rate, counts, size).

struct MovieWriteOptions {
    std::filesystem::path Directory;
    u64 Frames = 0;
    u64 WarmupFrames = 0;
};

struct MovieWriteSummary {
    u64 FramesWritten = 0;
    u64 AudioFramesWritten = 0;
};

class MovieRecorder final {
public:
    MovieRecorder() = default;
    ~MovieRecorder();
    MovieRecorder(const MovieRecorder&) = delete;
    MovieRecorder& operator=(const MovieRecorder&) = delete;

    [[nodiscard]] core::Result<void> Start(runtime::Runtime& EngineRuntime, const std::filesystem::path& Directory);
    // After a failure the recorder stops; later calls and Finish return that first error.
    [[nodiscard]] core::Result<void> CaptureNewFrames();
    void SetPaused(bool Paused) noexcept;
    [[nodiscard]] core::Result<MovieWriteSummary> Finish();

    [[nodiscard]] bool IsRecording() const noexcept;
    [[nodiscard]] u64 GetFramesWritten() const noexcept;

private:
    [[nodiscard]] core::Result<void> Stop(core::Error Failure);
    void StopAudio();

    runtime::Runtime* Engine = nullptr;
    std::filesystem::path Directory;
    u64 LastFrameSeen = 0;
    u64 FramesWritten = 0;
    u64 FramesNotRecorded = 0;
    u64 AudioFramesTaken = 0;
    u64 WrittenAudioFrames = 0;
    u64 AudioLagFrames = 0;
    u32 SampleRate = 0;
    u32 Channels = 0;
    u32 Width = 0;
    u32 Height = 0;
    bool Paused = false;
    std::optional<core::Error> Error;
    std::vector<f32> AudioSamples;
    std::vector<f32> FrameAudio;
    std::string CaptureMetadataText;
};

[[nodiscard]] core::Result<MovieWriteSummary> WriteMovie(
    runtime::Runtime& EngineRuntime,
    const MovieWriteOptions& Options
);

[[nodiscard]] core::Result<void> PrepareMovieDirectory(const std::filesystem::path& Directory);

[[nodiscard]] core::Result<void> WriteWavPcm16(
    const std::filesystem::path& FilePath,
    std::span<const f32> InterleavedSamples,
    u32 Channels,
    u32 SampleRate
);

}  // namespace plana::cli
