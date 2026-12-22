// Cooked video round trip: the cooker packs AV1 frames and fitted sound, VideoClip reads them back, and VideoDecoder
// shows the frame due at a time as Y/U/V planes. The clip is 4 red then 4 blue 64x64 frames
// (tests/support/TestTwoColorsIvf.h).

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/audio/AudioEngine.h"
#include "plana/video/VideoClip.h"
#include "plana/video/VideoDecoder.h"

#if defined(PLANA_HAS_COOKER)
#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "TestTwoColorsIvf.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/VideoCooker.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"

using namespace plana;

namespace {

constexpr u64 FrameMicroseconds = 125'000;

[[nodiscard]] video::VideoClip CookTwoColors(const cooker::DecodedAudio& Sound = {}) {
    core::Result<cooker::CookedVideo> Cooked = cooker::CookVideoData(test::TwoColorsIvf, Sound, core::Uuid{1u, 2u});
    REQUIRE(Cooked);
    core::Result<video::VideoClip> Clip = video::VideoClip::Read(std::move(Cooked->ContainerBytes));
    REQUIRE(Clip);
    return std::move(*Clip);
}

[[nodiscard]] u64 SoundLengthFrames(const video::VideoClip& Clip) {
    audio::AudioEngine Audio;
    REQUIRE(Audio.Initialize(audio::AudioEngineConfig{}));
    const std::span<const u8> Bytes = Clip.GetSoundBytes();
    const core::Result<audio::AudioStreamHandle> Sound =
        Audio.OpenStreamFromMemory(std::vector<u8>(Bytes.begin(), Bytes.end()), "video sound");
    REQUIRE(Sound);
    return Audio.GetStreamLengthFrames(*Sound);
}

// Middle pixel of each plane; compression moves flat colors by a few steps.
void CheckColor(const video::VideoPicture& Picture, i32 Luma, i32 ChromaBlue, i32 ChromaRed) {
    const usize Middle = (static_cast<usize>(Picture.Height / 2u) * Picture.Width) + (Picture.Width / 2u);
    const usize ChromaMiddle = (static_cast<usize>(Picture.Height / 4u) * (Picture.Width / 2u)) + (Picture.Width / 4u);
    CHECK(std::abs(static_cast<i32>(Picture.Luma[Middle]) - Luma) <= 6);
    CHECK(std::abs(static_cast<i32>(Picture.ChromaBlue[ChromaMiddle]) - ChromaBlue) <= 6);
    CHECK(std::abs(static_cast<i32>(Picture.ChromaRed[ChromaMiddle]) - ChromaRed) <= 6);
}

// BT.709 limited range: red is Y 63, U 102, V 240; blue is Y 32, U 240, V 118.
void CheckRed(const video::VideoPicture& Picture) {
    CheckColor(Picture, 63, 102, 240);
}

void CheckBlue(const video::VideoPicture& Picture) {
    CheckColor(Picture, 32, 240, 118);
}

[[nodiscard]] std::vector<u8> TwoColorsWith(usize Offset, std::span<const u8> Bytes) {
    std::vector<u8> Changed(test::TwoColorsIvf.begin(), test::TwoColorsIvf.end());
    std::ranges::copy(Bytes, Changed.begin() + static_cast<std::ptrdiff_t>(Offset));
    return Changed;
}

[[nodiscard]] bool RunFfmpeg(const std::string& Ffmpeg, const std::vector<std::string>& InputsAndOutput) {
    std::vector<std::string> Arguments = {"-nostdin", "-v", "error", "-y"};
    Arguments.insert(Arguments.end(), InputsAndOutput.begin(), InputsAndOutput.end());
    platform::ChildProcess Process;
    if (!Process.Start(platform::ProcessLaunchRequest{.ExecutablePath = Ffmpeg, .Arguments = std::move(Arguments)}, "")
             .has_value()) {
        return false;
    }
    Process.CloseInput();
    std::optional<i32> ExitCode;
    while (!ExitCode) {
        (void)Process.TakeOutputLines();
        (void)Process.TakeErrorLines();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ExitCode = Process.GetExitCode();
    }
    return ExitCode == 0;
}

[[nodiscard]] bool MakeTestPatternVideo(
    const std::string& Ffmpeg,
    const std::filesystem::path& Path,
    const std::vector<std::string>& SoundInput
) {
    std::vector<std::string> Arguments = {"-f", "lavfi", "-i", "testsrc2=size=96x64:rate=10:duration=0.5"};
    Arguments.insert(Arguments.end(), SoundInput.begin(), SoundInput.end());
    Arguments.insert(Arguments.end(), {"-pix_fmt", "yuv420p", Path.string()});
    return RunFfmpeg(Ffmpeg, Arguments);
}

}  // namespace

TEST_CASE("A cooked video keeps every AV1 frame with its time and a sound as long as the video", "[video][cooker]") {
    const video::VideoClip Clip = CookTwoColors();
    CHECK(Clip.GetHeader().Width == 64u);
    CHECK(Clip.GetHeader().Height == 64u);
    CHECK(Clip.GetHeader().DurationMicroseconds == 8u * FrameMicroseconds);
    REQUIRE(Clip.GetFrames().size() == 8u);
    for (usize Frame = 0; Frame < 8u; ++Frame) {
        CHECK(Clip.GetFrames()[Frame].TimeMicroseconds == Frame * FrameMicroseconds);
        CHECK_FALSE(Clip.GetFrameBytes(Frame).empty());
    }
    CHECK(SoundLengthFrames(Clip) == core::AudioSampleRateHz);
}

TEST_CASE("A video's sound is cut or padded with silence to the video's length", "[video][cooker]") {
    cooker::DecodedAudio Long{
        .Channels = 2u,
        .Samples = std::vector<f32>(static_cast<usize>(core::AudioSampleRateHz) * 6u, 0.25f)
    };
    CHECK(SoundLengthFrames(CookTwoColors(Long)) == core::AudioSampleRateHz);
    cooker::DecodedAudio Short{.Channels = 1u, .Samples = std::vector<f32>(core::AudioSampleRateHz / 4u, 0.25f)};
    CHECK(SoundLengthFrames(CookTwoColors(Short)) == core::AudioSampleRateHz);
}

TEST_CASE("Video cooking refuses data that is not AV1 in IVF", "[video][cooker]") {
    const std::vector<u8> NotIvf(64u, u8{7});
    CHECK_FALSE(cooker::CookVideoData(NotIvf, {}, core::Uuid{1u, 2u}));
    std::vector<u8> CutShort(test::TwoColorsIvf.begin(), test::TwoColorsIvf.end());
    CutShort.resize(CutShort.size() - 10u);
    CHECK_FALSE(cooker::CookVideoData(CutShort, {}, core::Uuid{1u, 2u}));
    CHECK_FALSE(video::VideoClip::Read(std::vector<u8>(test::TwoColorsIvf.begin(), test::TwoColorsIvf.end())));

    const std::array<u8, 4> Vp9 = {'V', 'P', '9', '0'};
    const core::Result<cooker::CookedVideo> NotAv1 = cooker::CookVideoData(TwoColorsWith(8u, Vp9), {}, {});
    REQUIRE_FALSE(NotAv1);
    CHECK(NotAv1.error().Message.contains("VP90"));
    const std::array<u8, 2> OddWidth = {63u, 0u};
    CHECK_FALSE(cooker::CookVideoData(TwoColorsWith(12u, OddWidth), {}, {}));
    const std::span<const u8> HeaderOnly = std::span(test::TwoColorsIvf).first(32u);
    CHECK_FALSE(cooker::CookVideoData(HeaderOnly, {}, {}));
}

TEST_CASE("The cooker turns an exported video into AV1 with ffmpeg and skips an unchanged source", "[video][cooker]") {
    const std::string Ffmpeg = platform::FindExecutableOnPath("ffmpeg");
    if (Ffmpeg.empty()) {
        SKIP("ffmpeg is not on PATH; only cooking a video needs it");
    }
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Temporary("plana_video_cook");
    const std::filesystem::path Source = Temporary.Path / "intro.mp4";
    const std::filesystem::path Silent = Temporary.Path / "silent.mp4";
    REQUIRE(
        MakeTestPatternVideo(Ffmpeg, Source, {"-f", "lavfi", "-i", "sine=frequency=440:duration=0.5", "-shortest"})
    );
    REQUIRE(MakeTestPatternVideo(Ffmpeg, Silent, {}));
    const std::string Output = (Temporary.Path / "cooked").string();

    const core::Result<cooker::VideoCookSummary> First =
        cooker::CookVideoFile(Source.string(), Output, cooker::VideoCookOptions{.LogicalKey = "game://videos/intro"});
    INFO((First ? std::string() : First.error().Message));
    REQUIRE(First);
    CHECK_FALSE(First->SkippedUpToDate);
    CHECK(First->Width == 96u);
    CHECK(First->Height == 64u);
    CHECK(First->FrameCount == 5u);
    CHECK(First->DurationMicroseconds == 500'000u);
    const core::Result<cooker::VideoCookSummary> Again =
        cooker::CookVideoFile(Source.string(), Output, cooker::VideoCookOptions{.LogicalKey = "game://videos/intro"});
    INFO((Again ? std::string() : Again.error().Message));
    REQUIRE(Again);
    CHECK(Again->SkippedUpToDate);

    const std::string SilentText = Silent.string();
    const std::array<std::string_view, 7>
        Args{"--input", SilentText, "--output", Output, "--prefix", "game://videos/silent", "--json"};
    CHECK(cooker::RunCookerCli(Args) == 0);
    const std::array<std::string_view, 7>
        Forced{"--input", SilentText, "--output", Output, "--prefix", "game://videos/silent", "--force"};
    CHECK(cooker::RunCookerCli(Forced) == 0);
    const std::string MissingText = (Temporary.Path / "none.mp4").string();
    const std::array<std::string_view, 4> Missing{"--input", MissingText, "--output", Output};
    CHECK(cooker::RunCookerCli(Missing) == 1);
    CHECK_FALSE(cooker::CookVideoFile(Source.string(), Output, cooker::VideoCookOptions{.LogicalKey = "videos/x"}));
}

TEST_CASE("Sound that starts after the picture stays late in the cooked video", "[video][cooker]") {
    const std::string Ffmpeg = platform::FindExecutableOnPath("ffmpeg");
    if (Ffmpeg.empty()) {
        SKIP("ffmpeg is not on PATH; only cooking a video needs it");
    }
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Temporary("plana_video_late_sound");
    const std::filesystem::path Source = Temporary.Path / "late.mkv";
    REQUIRE(MakeTestPatternVideo(
        Ffmpeg,
        Source,
        {"-itsoffset", "0.25", "-f", "lavfi", "-i", "sine=frequency=440:duration=0.25"}
    ));
    const core::Result<cooker::VideoCookSummary> Cooked = cooker::CookVideoFile(
        Source.string(),
        (Temporary.Path / "cooked").string(),
        cooker::VideoCookOptions{.LogicalKey = "game://videos/late"}
    );
    REQUIRE(Cooked);
    core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Temporary.Path / Cooked->CookedRelativePath);
    REQUIRE(Bytes);
    const core::Result<video::VideoClip> Clip = video::VideoClip::Read(std::move(*Bytes));
    REQUIRE(Clip);

    audio::AudioEngine Audio;
    REQUIRE(Audio.Initialize(audio::AudioEngineConfig{}));
    const std::span<const u8> Sound = Clip->GetSoundBytes();
    const core::Result<audio::AudioStreamHandle> Stream =
        Audio.OpenStreamFromMemory(std::vector<u8>(Sound.begin(), Sound.end()), "late sound");
    REQUIRE(Stream);
    REQUIRE(Audio.Play(*Stream));
    const u32 FifthSecondFrames = Audio.GetSampleRate() / 5u;
    std::vector<f32> Mixed(usize{FifthSecondFrames} * 2u);
    (void)Audio.ReadFrames(FifthSecondFrames, Mixed);
    CHECK(std::ranges::max(Mixed) < 0.001f);
    (void)Audio.ReadFrames(FifthSecondFrames, Mixed);
    CHECK(std::ranges::max(Mixed) > 0.05f);
    Audio.Shutdown();
}

TEST_CASE("A video whose picture size disagrees with its header or limit is refused", "[video]") {
    core::Result<cooker::CookedVideo> Cooked = cooker::CookVideoData(test::TwoColorsIvf, {}, core::Uuid{1u, 2u});
    REQUIRE(Cooked);
    const core::Result<asset::AssetContainerDirectory> Directory =
        asset::ParseAssetContainerDirectory(Cooked->ContainerBytes);
    REQUIRE(Directory);
    const asset::AssetChunkEntry* const HeaderChunk = asset::FindChunkEntry(Directory->Chunks, asset::ChunkVideoHeader);
    REQUIRE(HeaderChunk != nullptr);
    const auto WithSize = [&](u32 Width, u32 Height) {
        std::vector<u8> Bytes = Cooked->ContainerBytes;
        std::memcpy(Bytes.data() + HeaderChunk->OffsetBytes, &Width, sizeof(Width));
        std::memcpy(Bytes.data() + HeaderChunk->OffsetBytes + sizeof(Width), &Height, sizeof(Height));
        return video::VideoClip::Read(std::move(Bytes));
    };

    CHECK_FALSE(WithSize(16384u, 64u));

    const core::Result<video::VideoClip> Smaller = WithSize(32u, 32u);
    REQUIRE(Smaller);
    video::VideoDecoder Decoder;
    REQUIRE(Decoder.Open(*Smaller));
    CHECK_FALSE(Decoder.AdvanceTo(0u));
    CHECK_FALSE(Decoder.HasPicture());
}

TEST_CASE("The decoder shows the frame due at a time and starts over after Restart", "[video]") {
    const video::VideoClip Clip = CookTwoColors();
    video::VideoDecoder Decoder;
    REQUIRE(Decoder.Open(Clip));
    CHECK_FALSE(Decoder.HasPicture());

    const core::Result<bool> First = Decoder.AdvanceTo(0u);
    INFO((First ? std::string() : First.error().Message));
    REQUIRE(First);
    CHECK(*First);
    REQUIRE(Decoder.HasPicture());
    const video::VideoPicture Red = Decoder.GetPicture();
    CHECK(Red.Width == 64u);
    CHECK(Red.Height == 64u);
    CHECK(Red.Luma.size() == usize{64} * 64u);
    CHECK(Red.ChromaBlue.size() == usize{32} * 32u);
    CHECK(Red.ChromaRed.size() == usize{32} * 32u);
    CheckRed(Red);

    const core::Result<bool> Same = Decoder.AdvanceTo(FrameMicroseconds - 1u);
    REQUIRE(Same);
    CHECK_FALSE(*Same);

    const core::Result<bool> Later = Decoder.AdvanceTo(5u * FrameMicroseconds);
    REQUIRE(Later);
    CHECK(*Later);
    CHECK(Decoder.GetNextFrameIndex() == 6u);
    CheckBlue(Decoder.GetPicture());

    Decoder.Restart();
    const core::Result<bool> Again = Decoder.AdvanceTo(0u);
    INFO((Again ? std::string() : Again.error().Message));
    REQUIRE(Again);
    CHECK(*Again);
    CheckRed(Decoder.GetPicture());
}

#endif
