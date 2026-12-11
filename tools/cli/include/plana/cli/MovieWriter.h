#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/launch/Launch.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::cli {

// Offline movie output (`plana --write-movie <DIR>`): the runtime steps on its deterministic clock (one fixed tick per
// frame, or a virtual display rate with --frame-rate whose frames blend between ticks; never real time), every rendered
// frame is read back and saved as a PNG, and the audio the ticks mix is saved beside it, so picture and sound line up
// exactly whatever the machine's speed. scripts/encode_movie.py turns the folder into an MP4 with ffmpeg. Details:
// ARCHITECTURE 3.6 (Offline Movie Output).
//
// Folder contents: frame_000000.png ... (one per written frame, capture metadata in the first), audio.wav (16-bit PCM,
// engine sample rate and channels, exactly as long as the frames) and movie.json (frame rate, counts, size).

struct MovieWriteOptions {
    // Created when missing; refused when it already holds files, so frames of two runs never mix.
    std::filesystem::path Directory;
    // Frames saved to the folder.
    u64 Frames = launch::DefaultMovieFrames;
    // Frames simulated and rendered first but not saved (exposure and history settle); their audio is dropped too.
    u64 WarmupFrames = 0;
};

struct MovieWriteResult {
    bool Ok = false;
    std::string ErrorMessage;
    u64 FramesWritten = 0;
    u64 AudioFramesWritten = 0;
};

// Saves the frames a runtime renders, whoever steps it: WriteMovie below, or a test or tool that steps through
// `sim_step` and calls CaptureNewFrames from a frame boundary hook (Runtime::RegisterFrameBoundaryHook) and once more
// after its last step. Needs an initialized runtime with graphics active, the Headless mode, the deterministic clock
// and RuntimeConfig::EnableFrameReadback (else every frame would render twice).
class MovieRecorder final {
public:
    MovieRecorder() = default;
    ~MovieRecorder();
    MovieRecorder(const MovieRecorder&) = delete;
    MovieRecorder& operator=(const MovieRecorder&) = delete;

    // Checks the runtime, prepares Directory (see MovieWriteOptions::Directory) and starts collecting audio. Frames
    // the runtime ran before this call are never saved.
    [[nodiscard]] bool Start(runtime::Runtime& EngineRuntime, const std::filesystem::path& Directory);
    // Saves the frame the runtime rendered last, with exactly one frame of the audio mixed since. Needs exactly one new
    // frame since the previous call (none: does nothing); a skipped frame fails the recording, since its picture is
    // gone. While paused, the new frame and its audio are dropped instead (warm-up, a cut between scenes).
    [[nodiscard]] bool CaptureNewFrames();
    void SetPaused(bool Paused) noexcept;
    // Writes audio.wav and movie.json and stops collecting audio. Fails when any capture failed.
    [[nodiscard]] MovieWriteResult Finish();

    [[nodiscard]] bool IsRecording() const noexcept;
    [[nodiscard]] u64 GetFramesWritten() const noexcept;

private:
    [[nodiscard]] bool Fail(std::string Message);
    void StopAudio();

    runtime::Runtime* Engine = nullptr;
    std::filesystem::path Directory;
    u64 LastFrameSeen = 0;
    u64 FramesWritten = 0;
    u64 FramesDropped = 0;
    // Engine audio frames pulled so far (dropped frames included), the length the written frames' sound must have, and
    // how far sound may trail the frames.
    u64 AudioFramesTaken = 0;
    u64 WrittenAudioFrames = 0;
    u64 AudioLagFrames = 0;
    u32 SampleRate = 0;
    u32 Channels = 0;
    u32 Width = 0;
    u32 Height = 0;
    bool Paused = false;
    std::string Error;
    std::vector<f32> AudioSamples;
    std::vector<f32> FrameAudio;
    std::string CaptureMetadataText;
};

// Steps the runtime Options.WarmupFrames + Options.Frames frames and saves the last Options.Frames of them.
[[nodiscard]] MovieWriteResult WriteMovie(runtime::Runtime& EngineRuntime, const MovieWriteOptions& Options);

// Makes Directory the empty folder a movie is written to, creating it when missing. Refuses a file and a folder that
// already holds files, so the frames of two runs never mix.
[[nodiscard]] core::Result<void> PrepareMovieDirectory(const std::filesystem::path& Directory);

// Writes interleaved float samples (clamped to [-1, 1]) as a 16-bit PCM WAV file.
[[nodiscard]] bool WriteWavPcm16(
    const std::filesystem::path& FilePath,
    std::span<const f32> InterleavedSamples,
    u32 Channels,
    u32 SampleRate
);

}  // namespace plana::cli
