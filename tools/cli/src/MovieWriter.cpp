#include "plana/cli/MovieWriter.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"

namespace plana::cli {

namespace {

// The output ring only has to hold one frame's audio between pulls; a second of room absorbs any burst.
constexpr u32 MovieAudioRingSec = 1;

void WriteLittleEndian(std::ofstream& Stream, u32 Value, u32 ByteCount) {
    for (u32 Index = 0; Index < ByteCount; ++Index) {
        const char Byte = static_cast<char>((Value >> (8u * Index)) & 0xFFu);
        Stream.write(&Byte, 1);
    }
}

}  // namespace

core::Result<void> PrepareMovieDirectory(const std::filesystem::path& Directory) {
    std::error_code Error;
    if (std::filesystem::exists(Directory, Error)) {
        if (!std::filesystem::is_directory(Directory, Error)) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("--write-movie path '{}' is a file, not a folder", Directory.string())
            );
        }
        if (!std::filesystem::is_empty(Directory, Error)) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "--write-movie folder '{}' already holds files; pick a new folder so two runs never mix",
                    Directory.string()
                )
            );
        }
        return {};
    }
    if (!std::filesystem::create_directories(Directory, Error)) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("Cannot create --write-movie folder '{}': {}", Directory.string(), Error.message())
        );
    }
    return {};
}

namespace {

// Engine audio frames that belong to video frames [0, FrameNumber): rounded so any tick length stays in sync.
// The PNG capture metadata text as JSON (an empty object when there is none or it does not parse).
core::Json ParseCaptureMetadata(const std::string& Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    return Parsed.has_value() ? std::move(*Parsed) : core::Json::MakeObject();
}

u64 AudioFramesBefore(u64 FrameNumber, f64 FrameDurationSec, u32 SampleRate) {
    return static_cast<u64>(std::llround(static_cast<f64>(FrameNumber) * FrameDurationSec * SampleRate));
}

}  // namespace

bool WriteWavPcm16(
    const std::filesystem::path& FilePath,
    std::span<const f32> InterleavedSamples,
    u32 Channels,
    u32 SampleRate
) {
    if (Channels == 0u || SampleRate == 0u || (InterleavedSamples.size() % Channels) != 0u) {
        return false;
    }
    constexpr u32 BytesPerSample = 2;
    const u64 DataBytes = static_cast<u64>(InterleavedSamples.size()) * BytesPerSample;
    if (DataBytes > 0xFFFFFFFFull - 36u) {
        return false;
    }
    std::ofstream Stream(FilePath, std::ios::binary | std::ios::trunc);
    if (!Stream) {
        return false;
    }
    Stream.write("RIFF", 4);
    WriteLittleEndian(Stream, static_cast<u32>(36u + DataBytes), 4);
    Stream.write("WAVEfmt ", 8);
    WriteLittleEndian(Stream, 16u, 4);
    WriteLittleEndian(Stream, 1u, 2);  // PCM
    WriteLittleEndian(Stream, Channels, 2);
    WriteLittleEndian(Stream, SampleRate, 4);
    WriteLittleEndian(Stream, SampleRate * Channels * BytesPerSample, 4);
    WriteLittleEndian(Stream, Channels * BytesPerSample, 2);
    WriteLittleEndian(Stream, BytesPerSample * 8u, 2);
    Stream.write("data", 4);
    WriteLittleEndian(Stream, static_cast<u32>(DataBytes), 4);
    for (const f32 Sample : InterleavedSamples) {
        const f32 Clamped = std::clamp(Sample, -1.0f, 1.0f);
        const auto Quantized = static_cast<i16>(std::lround(Clamped * 32767.0f));
        WriteLittleEndian(Stream, static_cast<u32>(static_cast<u16>(Quantized)), 2);
    }
    return static_cast<bool>(Stream);
}

MovieRecorder::~MovieRecorder() {
    StopAudio();
}

bool MovieRecorder::Fail(std::string Message) {
    if (Error.empty()) {
        Error = std::move(Message);
    }
    return false;
}

void MovieRecorder::StopAudio() {
    if (Engine != nullptr) {
        Engine->GetAudioEngine().DisableOutputRing();
        Engine = nullptr;
    }
}

bool MovieRecorder::Start(runtime::Runtime& EngineRuntime, const std::filesystem::path& TargetDirectory) {
    const runtime::RuntimeConfig& Config = EngineRuntime.GetConfig();
    if (!EngineRuntime.IsGraphicsActive() || EngineRuntime.GetRenderer() == nullptr) {
        return Fail("--write-movie needs GPU rendering, which is unavailable");
    }
    if (Config.Mode != runtime::RuntimeMode::Headless || !Config.DeterministicClock || !Config.EnableFrameReadback) {
        return Fail("--write-movie needs the Headless mode, the deterministic clock and frame readback");
    }
    if (const core::Result<void> Prepared = PrepareMovieDirectory(TargetDirectory); !Prepared) {
        return Fail(Prepared.error().Message);
    }
    Engine = &EngineRuntime;
    Directory = TargetDirectory;
    LastFrameSeen = EngineRuntime.GetStats().FramesExecuted;
    audio::AudioEngine& Audio = EngineRuntime.GetAudioEngine();
    SampleRate = Audio.GetSampleRate();
    Channels = audio::DefaultChannels;
    Audio.EnableOutputRing(SampleRate * MovieAudioRingSec);
    AudioFramesTaken = 0;
    WrittenAudioFrames = 0;
    AudioLagFrames = Config.GetDeterministicFrameSec() == Config.GetFixedTimestepSec()
        ? 0u
        : static_cast<u64>(std::ceil(Config.GetFixedTimestepSec() * SampleRate));
    return true;
}

void MovieRecorder::SetPaused(bool PausedNow) noexcept {
    Paused = PausedNow;
}

bool MovieRecorder::IsRecording() const noexcept {
    return Engine != nullptr && Error.empty();
}

u64 MovieRecorder::GetFramesWritten() const noexcept {
    return FramesWritten;
}

bool MovieRecorder::CaptureNewFrames() {
    if (!IsRecording()) {
        return false;
    }
    const u64 FramesExecuted = Engine->GetStats().FramesExecuted;
    if (FramesExecuted == LastFrameSeen) {
        return true;
    }
    if (FramesExecuted != LastFrameSeen + 1u) {
        return Fail(
            std::format(
                "{} frames ran between two movie captures; call CaptureNewFrames after every frame",
                FramesExecuted - LastFrameSeen
            )
        );
    }
    LastFrameSeen = FramesExecuted;

    // Exactly one frame's worth of audio per video frame: paused or slow-motion ticks mix less, and the pull fills
    // the rest with silence, so sound never drifts against the picture.
    // With a frame rate other than the tick rate (--frame-rate), ticks mix a whole tick of sound on the frames they
    // run, so the sound may trail the frames by up to one tick before silence fills the gap.
    const f64 FrameDurationSec = Engine->GetConfig().GetDeterministicFrameSec();
    const u64 FrameNumber = FramesWritten + FramesDropped;
    const u64 Target = AudioFramesBefore(FrameNumber + 1u, FrameDurationSec, SampleRate);
    const u64 Floor = Target > AudioLagFrames ? Target - AudioLagFrames : 0u;
    const u64 Wanted = Target > AudioFramesTaken ? Target - AudioFramesTaken : 0u;
    u64 Take = std::min(Wanted, Engine->GetAudioEngine().GetOutputBufferedFrames());
    if (AudioFramesTaken + Take < Floor) {
        Take = Floor - AudioFramesTaken;
    }
    FrameAudio.assign(static_cast<usize>(Take) * Channels, 0.0f);
    (void)Engine->GetAudioEngine().PullOutputFrames(static_cast<u32>(Take), FrameAudio);
    AudioFramesTaken += Take;
    if (Paused) {
        ++FramesDropped;
        return true;
    }

    render::ImageRgba8 Image{};
    if (!Engine->GetRenderer()->CaptureOffscreenImage(Image)) {
        return Fail(std::format("Reading back frame {} failed", FramesExecuted));
    }
    for (usize Index = 3; Index < Image.Pixels.size(); Index += 4u) {
        Image.Pixels[Index] = 255u;
    }
    std::string MetadataText;
    if (FramesWritten == 0u) {
        CaptureMetadataText = core::ToCanonicalJsonText(Engine->BuildCaptureMetadata());
        MetadataText = CaptureMetadataText;
        Width = Image.Width;
        Height = Image.Height;
    }
    const std::filesystem::path FramePath = Directory / std::format("frame_{:06}.png", FramesWritten);
    if (!render::SavePng(FramePath, Image, MetadataText)) {
        return Fail(std::format("Saving '{}' failed", FramePath.string()));
    }
    AudioSamples.insert(AudioSamples.end(), FrameAudio.begin(), FrameAudio.end());
    WrittenAudioFrames += Target - AudioFramesBefore(FrameNumber, FrameDurationSec, SampleRate);
    ++FramesWritten;
    return true;
}

MovieWriteResult MovieRecorder::Finish() {
    MovieWriteResult Result{};
    Result.FramesWritten = FramesWritten;
    const f64 FrameDurationSec = Engine != nullptr ? Engine->GetConfig().GetDeterministicFrameSec() : 0.0;
    const bool WasRecording = Engine != nullptr;
    if (WasRecording && Error.empty()) {
        // The sound that trailed the last frames (see CaptureNewFrames), then silence: exactly as long as the frames.
        const usize Wanted = static_cast<usize>(WrittenAudioFrames) * Channels;
        if (AudioSamples.size() < Wanted) {
            FrameAudio.assign(Wanted - AudioSamples.size(), 0.0f);
            (void)Engine->GetAudioEngine().PullOutputFrames(static_cast<u32>(FrameAudio.size() / Channels), FrameAudio);
            AudioSamples.insert(AudioSamples.end(), FrameAudio.begin(), FrameAudio.end());
        }
        AudioSamples.resize(Wanted);
    }
    StopAudio();
    if (!Error.empty() || !WasRecording) {
        Result.ErrorMessage = Error.empty() ? "The movie recording never started" : Error;
        return Result;
    }
    if (!WriteWavPcm16(Directory / "audio.wav", AudioSamples, Channels, SampleRate)) {
        Result.ErrorMessage = "Saving audio.wav failed";
        return Result;
    }
    Result.AudioFramesWritten = AudioSamples.size() / Channels;

    const core::Json Description = {
        {"frame_rate", 1.0 / FrameDurationSec},
        {"frame_count", FramesWritten},
        {"dropped_frames", FramesDropped},
        {"width", Width},
        {"height", Height},
        {"frame_pattern", "frame_%06d.png"},
        {"audio_path", "audio.wav"},
        {"audio_sample_rate", SampleRate},
        {"audio_channels", Channels},
        {"audio_frame_count", Result.AudioFramesWritten},
        {"capture_metadata", ParseCaptureMetadata(CaptureMetadataText)},
    };
    std::ofstream DescriptionStream(Directory / "movie.json", std::ios::binary | std::ios::trunc);
    DescriptionStream << core::ToCanonicalJsonText(Description);
    if (!DescriptionStream) {
        Result.ErrorMessage = "Saving movie.json failed";
        return Result;
    }
    Result.Ok = true;
    return Result;
}

MovieWriteResult WriteMovie(runtime::Runtime& EngineRuntime, const MovieWriteOptions& Options) {
    if (Options.Frames == 0u) {
        return MovieWriteResult{.ErrorMessage = "--write-movie needs at least one frame"};
    }
    MovieRecorder Recorder;
    if (!Recorder.Start(EngineRuntime, Options.Directory)) {
        return Recorder.Finish();
    }
    const u64 TotalFrames = Options.WarmupFrames + Options.Frames;
    for (u64 FrameNumber = 0; FrameNumber < TotalFrames; ++FrameNumber) {
        if (!EngineRuntime.StepFrame()) {
            MovieWriteResult Result = Recorder.Finish();
            Result.Ok = false;
            Result.ErrorMessage = std::format("The runtime stopped at frame {} of {}", FrameNumber, TotalFrames);
            return Result;
        }
        Recorder.SetPaused(FrameNumber < Options.WarmupFrames);
        if (!Recorder.CaptureNewFrames()) {
            break;
        }
    }
    return Recorder.Finish();
}

}  // namespace plana::cli
