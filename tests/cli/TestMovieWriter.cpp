#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "plana/audio/AudioEngine.h"
#include "plana/cli/CliApp.h"
#include "plana/cli/MovieWriter.h"
#include "plana/core/Json.h"
#include "plana/platform/Process.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

struct WavContents {
    u32 Channels = 0;
    u32 SampleRate = 0;
    u32 BitsPerSample = 0;
    std::vector<i16> Samples;
};

[[nodiscard]] u32 ReadLittleEndian(const std::vector<char>& Bytes, usize Offset, usize ByteCount) {
    u32 Value = 0;
    for (usize Index = 0; Index < ByteCount; ++Index) {
        Value |= static_cast<u32>(static_cast<u8>(Bytes[Offset + Index])) << (8u * Index);
    }
    return Value;
}

[[nodiscard]] WavContents ReadWav(const std::filesystem::path& FilePath) {
    std::ifstream Stream(FilePath, std::ios::binary);
    REQUIRE(Stream);
    const std::vector<char> Bytes((std::istreambuf_iterator<char>(Stream)), std::istreambuf_iterator<char>());
    REQUIRE(Bytes.size() >= 44u);
    REQUIRE(std::string_view(Bytes.data(), 4) == "RIFF");
    REQUIRE(std::string_view(Bytes.data() + 8, 8) == "WAVEfmt ");
    REQUIRE(ReadLittleEndian(Bytes, 4, 4) == Bytes.size() - 8u);
    REQUIRE(ReadLittleEndian(Bytes, 20, 2) == 1u);
    REQUIRE(std::string_view(Bytes.data() + 36, 4) == "data");
    WavContents Result{};
    Result.Channels = ReadLittleEndian(Bytes, 22, 2);
    Result.SampleRate = ReadLittleEndian(Bytes, 24, 4);
    Result.BitsPerSample = ReadLittleEndian(Bytes, 34, 2);
    const u32 DataBytes = ReadLittleEndian(Bytes, 40, 4);
    REQUIRE(DataBytes == Bytes.size() - 44u);
    Result.Samples.resize(DataBytes / 2u);
    std::memcpy(Result.Samples.data(), Bytes.data() + 44, DataBytes);
    return Result;
}

[[nodiscard]] usize CountFrames(const std::filesystem::path& Directory) {
    usize Count = 0;
    for (const auto& Entry : std::filesystem::directory_iterator(Directory)) {
        const std::string Name = Entry.path().filename().string();
        if (Name.starts_with("frame_") && Name.ends_with(".png")) {
            ++Count;
        }
    }
    return Count;
}

}  // namespace

TEST_CASE("A movie folder must be new or empty", "[cli][movie]") {
    const test::ScopedTemporaryDirectory Parent("plana_movie_folder_test");
    const std::filesystem::path Fresh = Parent.Path / "fresh" / "clip";
    REQUIRE(cli::PrepareMovieDirectory(Fresh));
    CHECK(std::filesystem::is_directory(Fresh));
    CHECK(cli::PrepareMovieDirectory(Fresh));

    std::ofstream(Fresh / "frame_000000.png") << "x";
    const core::Result<void> Used = cli::PrepareMovieDirectory(Fresh);
    REQUIRE_FALSE(Used);
    CHECK(Used.error().Code == core::ErrorCode::Refused);
    CHECK(Used.error().Message.find("already holds files") != std::string::npos);

    const core::Result<void> File = cli::PrepareMovieDirectory(Fresh / "frame_000000.png");
    REQUIRE_FALSE(File);
    CHECK(File.error().Code == core::ErrorCode::Refused);
    CHECK(File.error().Message.find("is a file, not a folder") != std::string::npos);
}

TEST_CASE("WriteWavPcm16 writes a 16-bit PCM header and clamped samples", "[cli][movie][audio]") {
    const test::ScopedTemporaryDirectory Directory("plana_wav_test");
    const std::filesystem::path FilePath = Directory.Path / "tone.wav";
    const std::array<f32, 6> Samples = {0.0f, 1.0f, -1.0f, 0.5f, 2.0f, -3.0f};
    REQUIRE(cli::WriteWavPcm16(FilePath, Samples, 2, 48000));

    const WavContents Wav = ReadWav(FilePath);
    REQUIRE(Wav.Channels == 2u);
    REQUIRE(Wav.SampleRate == 48000u);
    REQUIRE(Wav.BitsPerSample == 16u);
    REQUIRE(Wav.Samples == std::vector<i16>{0, 32767, -32767, 16384, 32767, -32767});

    REQUIRE(!cli::WriteWavPcm16(FilePath, std::span<const f32>(Samples).first(5), 2, 48000));
    REQUIRE(!cli::WriteWavPcm16(FilePath, Samples, 0, 48000));
    const core::Result<void> IntoFolder = cli::WriteWavPcm16(Directory.Path, Samples, 2, 48000);
    REQUIRE_FALSE(IntoFolder);
    CHECK(IntoFolder.error().Code == core::ErrorCode::IoFailed);
}

TEST_CASE(
    "Offline movie output saves every frame and audio that starts on the same frame as the picture",
    "[cli][movie][render][audio]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    constexpr u64 WarmupFrames = 2;
    constexpr u64 Frames = 6;
    constexpr u64 ToneStartFrame = 3;

    runtime::Runtime EngineRuntime;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-movie-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.DeterministicClock = true;
    Config.EnableFrameReadback = true;
    Config.EnableHotReload = false;
    Config.Window.Width = 160;
    Config.Window.Height = 90;
    if (!EngineRuntime.Initialize(Config) || !EngineRuntime.IsGraphicsActive()) {
        EngineRuntime.Shutdown();
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping offline movie test");
    }
    EngineRuntime.ClearWorldScene("empty");

    audio::AudioEngine& Audio = EngineRuntime.GetAudioEngine();
    const u32 SampleRate = Audio.GetSampleRate();
    const auto FrameAudio = static_cast<u64>(std::llround(Config.GetFixedTimestepSec() * SampleRate));
    const core::Result<audio::AudioStreamHandle> ToneOpened =
        Audio.OpenStreamFromPcm(std::vector<f32>(static_cast<usize>(SampleRate) * 2u, 0.25f), 2, "movie_test_tone");
    if (!ToneOpened) {
        FAIL(ToneOpened.error().Message);
    }
    const audio::AudioStreamHandle Tone = *ToneOpened;
    REQUIRE(Audio.Play(Tone, (WarmupFrames + ToneStartFrame) * FrameAudio));

    const test::ScopedTemporaryDirectory Parent("plana_movie_test");
    const std::filesystem::path Directory = Parent.Path / "clip";
    const core::Result<cli::MovieWriteSummary> Result = cli::WriteMovie(
        EngineRuntime,
        cli::MovieWriteOptions{.Directory = Directory, .Frames = Frames, .WarmupFrames = WarmupFrames}
    );
    INFO((Result ? std::string() : Result.error().Message));
    REQUIRE(Result);
    REQUIRE(Result->FramesWritten == Frames);
    REQUIRE(Result->AudioFramesWritten == Frames * FrameAudio);
    REQUIRE(CountFrames(Directory) == Frames);

    const plana::core::Result<plana::render::ImageRgba8> FirstLoaded =
        plana::render::LoadPng(Directory / "frame_000000.png");
    REQUIRE(FirstLoaded);
    const plana::render::ImageRgba8& First = *FirstLoaded;
    REQUIRE(First.Width == 160u);
    REQUIRE(First.Height == 90u);
    REQUIRE(render::ReadPngCaptureMetadata(Directory / "frame_000000.png"));
    REQUIRE(!render::ReadPngCaptureMetadata(Directory / "frame_000001.png"));

    const WavContents Wav = ReadWav(Directory / "audio.wav");
    REQUIRE(Wav.SampleRate == SampleRate);
    REQUIRE(Wav.Channels == 2u);
    REQUIRE(Wav.Samples.size() == Frames * FrameAudio * 2u);
    const auto ToneStartSample = static_cast<usize>(ToneStartFrame * FrameAudio * 2u);
    for (usize Index = 0; Index < ToneStartSample; ++Index) {
        REQUIRE(Wav.Samples[Index] == 0);
    }
    for (usize Index = ToneStartSample; Index < Wav.Samples.size(); ++Index) {
        REQUIRE(Wav.Samples[Index] > 100);
    }

    const core::Json Description = plana::test::ReadJsonFile(Directory / "movie.json");
    REQUIRE(Description["frame_count"] == Frames);
    REQUIRE(Description["dropped_frames"] == WarmupFrames);
    REQUIRE(Description["frame_rate"].AsF64().value_or(0.0) == 60.0);
    REQUIRE(Description["audio_frame_count"] == Frames * FrameAudio);
    REQUIRE(Description["capture_metadata"].IsObject());

    const core::Result<cli::MovieWriteSummary> Again =
        cli::WriteMovie(EngineRuntime, cli::MovieWriteOptions{.Directory = Directory, .Frames = 1});
    REQUIRE(!Again);
    REQUIRE(CountFrames(Directory) == Frames);

    cli::MovieRecorder Skipping;
    REQUIRE(Skipping.Start(EngineRuntime, Parent.Path / "skipping"));
    REQUIRE(Skipping.IsRecording());
    REQUIRE(Skipping.CaptureNewFrames());
    REQUIRE(Skipping.GetFramesWritten() == 0u);
    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(!Skipping.CaptureNewFrames());
    REQUIRE(!Skipping.IsRecording());
    REQUIRE(!Skipping.Finish());
    EngineRuntime.Shutdown();

    const std::filesystem::path CliDirectory = Parent.Path / "cli_clip";
    const std::string CliDirectoryText = CliDirectory.string();
    const std::array<std::string_view, 9> Args = {
        "--write-movie",
        CliDirectoryText,
        "--frames",
        "2",
        "--width",
        "160",
        "--height",
        "90",
        "--no-hot-reload",
    };
    REQUIRE(cli::RunCli(Args) == 0);
    REQUIRE(CountFrames(CliDirectory) == 2u);
    REQUIRE(std::filesystem::exists(CliDirectory / "audio.wav"));
    REQUIRE(cli::RunCli(Args) != 0);
}

TEST_CASE("Offline movie output refuses a runtime without frame readback", "[cli][movie]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime EngineRuntime;
    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.EnableHotReload = false;
    REQUIRE(EngineRuntime.Initialize(Config));
    const test::ScopedTemporaryDirectory Parent("plana_movie_refuse_test");
    const core::Result<cli::MovieWriteSummary> Result =
        cli::WriteMovie(EngineRuntime, cli::MovieWriteOptions{.Directory = Parent.Path / "clip", .Frames = 1});
    REQUIRE(!Result);
    REQUIRE(Result.error().Code == core::ErrorCode::Unsupported);
    REQUIRE(Result.error().Message.find("GPU rendering") != std::string::npos);
    REQUIRE(!std::filesystem::exists(Parent.Path / "clip"));

    cli::MovieRecorder Recorder;
    REQUIRE(!Recorder.Start(EngineRuntime, Parent.Path / "clip"));
    const core::Result<void> Captured = Recorder.CaptureNewFrames();
    REQUIRE(!Captured);
    REQUIRE(Captured.error().Message.find("GPU rendering") != std::string::npos);
    const core::Result<cli::MovieWriteSummary> Finished = Recorder.Finish();
    REQUIRE(!Finished);
    REQUIRE(Finished.error().Message.find("GPU rendering") != std::string::npos);
    REQUIRE(!cli::MovieRecorder().IsRecording());
    REQUIRE(!cli::MovieRecorder().Finish());
    REQUIRE(!cli::WriteMovie(EngineRuntime, cli::MovieWriteOptions{.Directory = Parent.Path / "none", .Frames = 0}));
    EngineRuntime.Shutdown();
}

TEST_CASE("Offline movie of the stage timeline for review", "[cli][movie][render][audio][review_movie]") {
    const std::string MovieRoot = platform::ReadEnvironmentVariable("PLANA_REVIEW_MOVIE_DIR");
    if (MovieRoot.empty()) {
        SKIP("Review movies are rendered only when PLANA_REVIEW_MOVIE_DIR collects them");
    }
    const test::ScopedConsoleSilence ConsoleSilence;
    const std::filesystem::path Directory = std::filesystem::path(MovieRoot) / "stage_timeline";
    std::error_code RemoveError;
    std::filesystem::remove_all(Directory, RemoveError);

    runtime::Runtime EngineRuntime;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-movie-review";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = false;
    Config.DeterministicClock = true;
    Config.EnableFrameReadback = true;
    Config.EnableHotReload = false;
#if defined(PLANA_TEST_CONTENT_DIR)
    Config.ContentRootDirectory = PLANA_TEST_CONTENT_DIR;
#endif
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/stage_timeline.scene.json";
    Config.Window.Width = 480;
    Config.Window.Height = 270;
    if (!EngineRuntime.Initialize(Config) || !EngineRuntime.IsGraphicsActive()) {
        EngineRuntime.Shutdown();
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the review clip");
    }
    const core::Result<cli::MovieWriteSummary> Result = cli::WriteMovie(
        EngineRuntime,
        cli::MovieWriteOptions{.Directory = Directory, .Frames = 240, .WarmupFrames = 0}
    );
    INFO((Result ? std::string() : Result.error().Message));
    REQUIRE(Result);
    REQUIRE(Result->FramesWritten == 240u);
    EngineRuntime.Shutdown();
}
