#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/audio/AudioEngine.h"
#include "plana/cli/CliApp.h"
#include "plana/cli/MovieWriter.h"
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

TEST_CASE("CLI --write-movie parses into a headless rendered run with a 15 s default", "[cli][movie]") {
    const std::array<std::string_view, 2> DefaultArgs = {"--write-movie", "scratch/video/clip"};
    const cli::ParseResult Default = cli::ParseArgs(DefaultArgs);
    REQUIRE(Default.Ok);
    REQUIRE(Default.Options.MovieDirectory == "scratch/video/clip");
    REQUIRE(Default.Options.Graphics == runtime::GraphicsMode::Enabled);
    REQUIRE(Default.Options.Mode == runtime::RuntimeMode::Headless);
    REQUIRE(Default.Options.Frames == cli::DefaultMovieFrames);

    const std::array<std::string_view, 6> CountedArgs = {
        "--write-movie",
        "clip",
        "--frames",
        "120",
        "--warmup-frames",
        "30",
    };
    const cli::ParseResult Counted = cli::ParseArgs(CountedArgs);
    REQUIRE(Counted.Ok);
    REQUIRE(Counted.Options.Frames == 120u);
    REQUIRE(Counted.Options.WarmupFrames == 30u);

    const std::array<std::string_view, 3> WindowArgs = {"--window", "--write-movie", "clip"};
    REQUIRE(!cli::ParseArgs(WindowArgs).Ok);
    const std::array<std::string_view, 3> NoRenderArgs = {"--no-render", "--write-movie", "clip"};
    REQUIRE(!cli::ParseArgs(NoRenderArgs).Ok);
    const std::array<std::string_view, 4> ZeroFramesArgs = {"--write-movie", "clip", "--frames", "0"};
    REQUIRE(!cli::ParseArgs(ZeroFramesArgs).Ok);
    const std::array<std::string_view, 1> MissingValueArgs = {"--write-movie"};
    REQUIRE(!cli::ParseArgs(MissingValueArgs).Ok);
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

    // A constant signal that starts exactly at written frame ToneStartFrame: every sample before it is silent.
    audio::AudioEngine& Audio = EngineRuntime.GetAudioEngine();
    const u32 SampleRate = Audio.GetSampleRate();
    const auto FrameAudio = static_cast<u64>(std::llround(Config.FixedTimestepSec * SampleRate));
    std::string StreamError;
    const audio::AudioStreamHandle Tone = Audio.OpenStreamFromPcm(
        std::vector<f32>(static_cast<usize>(SampleRate) * 2u, 0.25f),
        2,
        "movie_test_tone",
        StreamError
    );
    REQUIRE(StreamError.empty());
    REQUIRE(Audio.Play(Tone, (WarmupFrames + ToneStartFrame) * FrameAudio));

    const test::ScopedTemporaryDirectory Parent("plana_movie_test");
    const std::filesystem::path Directory = Parent.Path / "clip";
    const cli::MovieWriteResult Result = cli::WriteMovie(
        EngineRuntime,
        cli::MovieWriteOptions{.Directory = Directory, .Frames = Frames, .WarmupFrames = WarmupFrames}
    );
    INFO(Result.ErrorMessage);
    REQUIRE(Result.Ok);
    REQUIRE(Result.FramesWritten == Frames);
    REQUIRE(Result.AudioFramesWritten == Frames * FrameAudio);
    REQUIRE(CountFrames(Directory) == Frames);

    render::ImageRgba8 First{};
    REQUIRE(render::LoadPng(Directory / "frame_000000.png", First));
    REQUIRE(First.Width == 160u);
    REQUIRE(First.Height == 90u);
    std::string MetadataText;
    REQUIRE(render::ReadPngCaptureMetadata(Directory / "frame_000000.png", MetadataText));
    REQUIRE(!render::ReadPngCaptureMetadata(Directory / "frame_000001.png", MetadataText));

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

    std::ifstream DescriptionStream(Directory / "movie.json");
    const nlohmann::json Description = nlohmann::json::parse(DescriptionStream);
    REQUIRE(Description["frame_count"] == Frames);
    REQUIRE(Description["dropped_frames"] == WarmupFrames);
    REQUIRE(Description["frame_rate"].get<double>() == 60.0);
    REQUIRE(Description["audio_frame_count"] == Frames * FrameAudio);
    REQUIRE(Description["capture_metadata"].is_object());

    // Frames of two runs never mix: a folder that already holds files is refused.
    const cli::MovieWriteResult Again =
        cli::WriteMovie(EngineRuntime, cli::MovieWriteOptions{.Directory = Directory, .Frames = 1});
    REQUIRE(!Again.Ok);
    REQUIRE(CountFrames(Directory) == Frames);

    // A recorder that misses a frame fails: that frame's picture is gone.
    cli::MovieRecorder Skipping;
    REQUIRE(Skipping.Start(EngineRuntime, Parent.Path / "skipping"));
    REQUIRE(Skipping.IsRecording());
    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(!Skipping.CaptureNewFrames());
    REQUIRE(!Skipping.IsRecording());
    REQUIRE(!Skipping.Finish().Ok);
    EngineRuntime.Shutdown();

    // The CLI path: plana --write-movie <DIR>.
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
    const cli::MovieWriteResult Result =
        cli::WriteMovie(EngineRuntime, cli::MovieWriteOptions{.Directory = Parent.Path / "clip", .Frames = 1});
    REQUIRE(!Result.Ok);
    REQUIRE(!Result.ErrorMessage.empty());
    REQUIRE(!std::filesystem::exists(Parent.Path / "clip"));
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
    // 4 s at 60 Hz: long enough to hear the tone against the camera cuts.
    const cli::MovieWriteResult Result = cli::WriteMovie(
        EngineRuntime,
        cli::MovieWriteOptions{.Directory = Directory, .Frames = 240, .WarmupFrames = 0}
    );
    INFO(Result.ErrorMessage);
    REQUIRE(Result.Ok);
    REQUIRE(Result.FramesWritten == 240u);
    EngineRuntime.Shutdown();
}

TEST_CASE("CLI --game-content-root names the folder behind game://", "[cli]") {
    const std::array<std::string_view, 2> Args = {"--game-content-root", "scratch/game_content"};
    const cli::ParseResult Parsed = cli::ParseArgs(Args);
    REQUIRE(Parsed.Ok);
    CHECK(Parsed.Options.GameContentRootDirectory == "scratch/game_content");
    const std::array<std::string_view, 1> MissingValue = {"--game-content-root"};
    CHECK_FALSE(cli::ParseArgs(MissingValue).Ok);
}
