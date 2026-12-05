#include "plana/cli/MovieWriter.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <system_error>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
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

MovieWriteResult Fail(MovieWriteResult Result, std::string Message) {
    Result.Ok = false;
    Result.ErrorMessage = std::move(Message);
    return Result;
}

bool PrepareDirectory(const std::filesystem::path& Directory, std::string& OutError) {
    std::error_code Error;
    if (std::filesystem::exists(Directory, Error)) {
        if (!std::filesystem::is_directory(Directory, Error)) {
            OutError = std::format("--write-movie path '{}' is a file, not a folder", Directory.string());
            return false;
        }
        if (!std::filesystem::is_empty(Directory, Error)) {
            OutError = std::format(
                "--write-movie folder '{}' already holds files; pick a new folder so two runs never mix",
                Directory.string()
            );
            return false;
        }
        return true;
    }
    if (!std::filesystem::create_directories(Directory, Error)) {
        OutError = std::format("Cannot create --write-movie folder '{}': {}", Directory.string(), Error.message());
        return false;
    }
    return true;
}

// Engine audio frames that belong to video frames [0, FrameNumber): rounded so any tick length stays in sync.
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

MovieWriteResult WriteMovie(runtime::Runtime& EngineRuntime, const MovieWriteOptions& Options) {
    MovieWriteResult Result{};
    const runtime::RuntimeConfig& Config = EngineRuntime.GetConfig();
    render::Renderer* const Renderer = EngineRuntime.GetRenderer();
    if (!EngineRuntime.IsGraphicsActive() || Renderer == nullptr) {
        return Fail(Result, "--write-movie needs GPU rendering, which is unavailable");
    }
    if (Config.Mode != runtime::RuntimeMode::Headless || !Config.DeterministicClock || !Config.EnableFrameReadback) {
        return Fail(Result, "--write-movie needs the Headless mode, the deterministic clock and frame readback");
    }
    if (Options.Frames == 0u) {
        return Fail(Result, "--write-movie needs at least one frame");
    }
    std::string DirectoryError;
    if (!PrepareDirectory(Options.Directory, DirectoryError)) {
        return Fail(Result, DirectoryError);
    }

    audio::AudioEngine& Audio = EngineRuntime.GetAudio();
    const u32 SampleRate = Audio.GetSampleRate();
    const u32 Channels = audio::DefaultChannels;
    Audio.EnableOutputRing(SampleRate * MovieAudioRingSec);

    const f64 FrameDurationSec = Config.FixedTimestepSec;
    const u64 TotalFrames = Options.WarmupFrames + Options.Frames;
    std::vector<f32> AudioSamples;
    AudioSamples.reserve(
        static_cast<usize>(AudioFramesBefore(Options.Frames, FrameDurationSec, SampleRate)) * Channels
    );
    std::vector<f32> FrameAudio;
    render::ImageRgba8 Image{};
    nlohmann::json CaptureMetadata;

    for (u64 FrameNumber = 0; FrameNumber < TotalFrames; ++FrameNumber) {
        if (!EngineRuntime.StepFrame()) {
            Audio.DisableOutputRing();
            return Fail(Result, std::format("The runtime stopped at frame {} of {}", FrameNumber, TotalFrames));
        }
        // Exactly one frame's worth of audio per video frame: paused or slow-motion ticks mix less, and the pull
        // fills the rest with silence, so sound never drifts against the picture.
        const auto AudioFrames = static_cast<u32>(
            AudioFramesBefore(FrameNumber + 1u, FrameDurationSec, SampleRate) -
            AudioFramesBefore(FrameNumber, FrameDurationSec, SampleRate)
        );
        FrameAudio.assign(static_cast<usize>(AudioFrames) * Channels, 0.0f);
        (void)Audio.PullOutputFrames(AudioFrames, FrameAudio);
        if (FrameNumber < Options.WarmupFrames) {
            continue;
        }

        if (!Renderer->CaptureOffscreenImage(Image)) {
            Audio.DisableOutputRing();
            return Fail(Result, std::format("Reading back frame {} failed", FrameNumber));
        }
        for (usize Index = 3; Index < Image.Pixels.size(); Index += 4u) {
            Image.Pixels[Index] = 255u;
        }
        const u64 WrittenIndex = FrameNumber - Options.WarmupFrames;
        std::string MetadataText;
        if (WrittenIndex == 0u) {
            CaptureMetadata = EngineRuntime.BuildCaptureMetadata();
            MetadataText = core::ToCanonicalJsonText(CaptureMetadata);
        }
        const std::filesystem::path FramePath = Options.Directory / std::format("frame_{:06}.png", WrittenIndex);
        if (!render::SavePng(FramePath, Image, MetadataText)) {
            Audio.DisableOutputRing();
            return Fail(Result, std::format("Saving '{}' failed", FramePath.string()));
        }
        AudioSamples.insert(AudioSamples.end(), FrameAudio.begin(), FrameAudio.end());
        ++Result.FramesWritten;
    }
    Audio.DisableOutputRing();

    if (!WriteWavPcm16(Options.Directory / "audio.wav", AudioSamples, Channels, SampleRate)) {
        return Fail(Result, "Saving audio.wav failed");
    }
    Result.AudioFramesWritten = AudioSamples.size() / Channels;

    const nlohmann::json Description = {
        {"frame_rate", 1.0 / FrameDurationSec},
        {"frame_count", Result.FramesWritten},
        {"warmup_frames", Options.WarmupFrames},
        {"width", Image.Width},
        {"height", Image.Height},
        {"frame_pattern", "frame_%06d.png"},
        {"audio_path", "audio.wav"},
        {"audio_sample_rate", SampleRate},
        {"audio_channels", Channels},
        {"audio_frame_count", Result.AudioFramesWritten},
        {"capture_metadata", CaptureMetadata},
    };
    std::ofstream DescriptionStream(Options.Directory / "movie.json", std::ios::binary | std::ios::trunc);
    DescriptionStream << core::ToCanonicalJsonText(Description);
    if (!DescriptionStream) {
        return Fail(Result, "Saving movie.json failed");
    }
    Result.Ok = true;
    return Result;
}

}  // namespace plana::cli
