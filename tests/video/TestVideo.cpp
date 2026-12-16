// Cooked video round trip: the cooker packs AV1 frames and fitted sound, VideoClip reads them back, and VideoDecoder
// shows the frame due at a time as Y/U/V planes. The clip is 4 red then 4 blue 64x64 frames
// (tests/support/TestTwoColorsIvf.h).

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <span>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/video/VideoClip.h"
#include "plana/video/VideoDecoder.h"

#if defined(PLANA_HAS_COOKER)
#include "TestTwoColorsIvf.h"
#include "plana/cooker/VideoCooker.h"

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
}

TEST_CASE("The decoder shows the frame due at a time and starts over after Restart", "[video]") {
    const video::VideoClip Clip = CookTwoColors();
    video::VideoDecoder Decoder;
    REQUIRE(Decoder.Open(Clip));
    CHECK_FALSE(Decoder.HasPicture());

    const core::Result<bool> First = Decoder.AdvanceTo(0u);
    REQUIRE(First);
    CHECK(*First);
    REQUIRE(Decoder.HasPicture());
    const video::VideoPicture Red = Decoder.GetPicture();
    CHECK(Red.Width == 64u);
    CHECK(Red.Height == 64u);
    CHECK(Red.Luma.size() == 64u * 64u);
    CHECK(Red.ChromaBlue.size() == 32u * 32u);
    CHECK(Red.ChromaRed.size() == 32u * 32u);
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
    REQUIRE(Again);
    CHECK(*Again);
    CheckRed(Decoder.GetPicture());
}

#endif
