#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <numbers>
#include <span>
#include <string>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"

namespace {

using namespace plana;

constexpr u32 SampleRate = core::AudioSampleRateHz;
constexpr u32 Channels = audio::DefaultChannels;
constexpr u32 TickFrames = 800;  // One 60 Hz tick at 48 kHz.
constexpr u64 TickFrames64 = TickFrames;

[[nodiscard]] std::vector<f32> MakeSignal(u32 Frames) {
    std::vector<f32> Samples(static_cast<usize>(Frames) * Channels);
    for (u32 Frame = 0; Frame < Frames; ++Frame) {
        const f64 Time = static_cast<f64>(Frame) / SampleRate;
        const f64 Ramp = 0.25 + (0.5 * static_cast<f64>(Frame) / Frames);
        Samples[static_cast<usize>(Frame) * 2u] =
            static_cast<f32>(Ramp * std::sin(2.0 * std::numbers::pi * 440.0 * Time));
        Samples[(static_cast<usize>(Frame) * 2u) + 1u] =
            static_cast<f32>(Ramp * std::sin(2.0 * std::numbers::pi * 3000.0 * Time));
    }
    return Samples;
}

[[nodiscard]] std::vector<u8> EncodeWav16(std::span<const f32> Samples) {
    std::vector<u8> Bytes;
    const auto Put32 = [&](u32 Value) {
        for (u32 Shift = 0; Shift < 32u; Shift += 8u) {
            Bytes.push_back(static_cast<u8>((Value >> Shift) & 0xFFu));
        }
    };
    const auto Put16 = [&](u16 Value) {
        Bytes.push_back(static_cast<u8>(Value & 0xFFu));
        Bytes.push_back(static_cast<u8>(Value >> 8u));
    };
    const auto PutTag = [&](const char* Tag) {
        Bytes.insert(Bytes.end(), Tag, Tag + 4);
    };
    const u32 DataBytes = static_cast<u32>(Samples.size() * sizeof(i16));
    PutTag("RIFF");
    Put32(36u + DataBytes);
    PutTag("WAVE");
    PutTag("fmt ");
    Put32(16u);
    Put16(1u);  // PCM
    Put16(static_cast<u16>(Channels));
    Put32(SampleRate);
    Put32(SampleRate * Channels * 2u);
    Put16(static_cast<u16>(Channels * 2u));
    Put16(16u);
    PutTag("data");
    Put32(DataBytes);
    for (const f32 Sample : Samples) {
        const auto Quantized = static_cast<i16>(std::lround(std::clamp(Sample, -1.0f, 1.0f) * 32767.0f));
        Put16(static_cast<u16>(Quantized));
    }
    return Bytes;
}

[[nodiscard]] f32 MaxAbsoluteDiff(std::span<const f32> A, std::span<const f32> B) {
    REQUIRE(A.size() == B.size());
    f32 Max = 0.0f;
    for (usize Index = 0; Index < A.size(); ++Index) {
        Max = std::max(Max, std::abs(A[Index] - B[Index]));
    }
    return Max;
}

std::vector<f32> ReadTicks(audio::AudioEngine& Engine, u32 Ticks) {
    std::vector<f32> All;
    std::vector<f32> Tick(static_cast<usize>(TickFrames) * Channels);
    for (u32 Index = 0; Index < Ticks; ++Index) {
        REQUIRE(Engine.ReadFrames(TickFrames, Tick) == TickFrames);
        All.insert(All.end(), Tick.begin(), Tick.end());
    }
    return All;
}

}  // namespace

TEST_CASE("Audio engine plays a PCM stream sample-exact and keeps a frame clock", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    CHECK(Engine.GetClockFrames() == 0u);

    const std::vector<f32> Signal = MakeSignal(TickFrames * 20u);
    const core::Result<audio::AudioStreamHandle> MusicOpened =
        Engine.OpenStreamFromPcm(Signal, Channels, audio::SoundCategory::Effects, "signal");
    if (!MusicOpened) {
        FAIL(MusicOpened.error().Message);
    }
    const audio::AudioStreamHandle Music = *MusicOpened;
    REQUIRE(Music.IsValid());
    CHECK(Engine.GetStreamLengthFrames(Music) == TickFrames64 * 20u);
    CHECK_FALSE(Engine.IsPlaying(Music));

    const std::vector<f32> Silent = ReadTicks(Engine, 2u);
    CHECK(MaxAbsoluteDiff(Silent, std::vector<f32>(Silent.size(), 0.0f)) == 0.0f);
    CHECK(Engine.GetClockFrames() == TickFrames64 * 2u);
    CHECK(Engine.GetStreamCursorFrames(Music) == 0u);

    Engine.Play(Music);
    CHECK(Engine.IsPlaying(Music));
    const std::vector<f32> Played = ReadTicks(Engine, 5u);
    INFO("first samples " << Played[0] << ", " << Played[2] << " vs " << Signal[0] << ", " << Signal[2]);
    CHECK(MaxAbsoluteDiff(Played, std::span(Signal).first(Played.size())) <= 1.0e-6f);
    CHECK(Engine.GetStreamCursorFrames(Music) == TickFrames64 * 5u);
    CHECK(Engine.GetClockFrames() == TickFrames64 * 7u);

    Engine.Pause(Music);
    ReadTicks(Engine, 1u);
    CHECK(Engine.GetStreamCursorFrames(Music) == TickFrames64 * 5u);
    CHECK(Engine.GetClockFrames() == TickFrames64 * 8u);

    const core::Json Json = Engine.Inspect();
    CHECK(Json["initialized"] == true);
    CHECK(Json["device_open"] == false);
    CHECK(Json["output"] == "offline");
    CHECK(Json["sample_rate"] == SampleRate);
    REQUIRE(Json["streams"].Size() == 1u);
    CHECK(Json["streams"][0]["cursor_frames"] == TickFrames64 * 5u);
    CHECK(Json["codec"].AsString()->find("libopus") != std::string::npos);

    Engine.CloseStream(Music);
    CHECK(Engine.GetStreamCount() == 0u);
    Engine.Shutdown();
    CHECK_FALSE(Engine.IsInitialized());
}

TEST_CASE("Loud sounds together are turned down instead of clipped, then the mix returns to normal", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    const std::vector<f32> Loud(static_cast<usize>(TickFrames) * 2u * Channels, 0.8f);
    const std::vector<f32> Quiet(static_cast<usize>(TickFrames) * 80u * Channels, 0.25f);
    for (const std::vector<f32>& Samples : {Loud, Loud, Quiet}) {
        const core::Result<audio::AudioStreamHandle> Opened =
            Engine.OpenStreamFromPcm(Samples, Channels, audio::SoundCategory::Effects, "constant");
        REQUIRE(Opened);
        Engine.Play(*Opened);
    }
    const std::vector<f32> Together = ReadTicks(Engine, 2u);
    CHECK(std::ranges::max(Together) <= 1.0f + 1.0e-6f);
    CHECK(std::ranges::min(Together) > 0.99f);
    const std::vector<f32> After = ReadTicks(Engine, 1u);
    CHECK(After.front() < 0.25f);
    CHECK(After.back() > After.front());
    ReadTicks(Engine, 60u);
    CHECK(ReadTicks(Engine, 1u) == std::vector<f32>(static_cast<usize>(TickFrames) * Channels, 0.25f));
    Engine.Shutdown();
}

TEST_CASE("Audio seeks give the same samples whatever the previous position", "[audio]") {
    const std::vector<f32> Signal = MakeSignal(TickFrames * 30u);
    constexpr u64 Target = (TickFrames64 * 12u) + 123u;

    const auto ReadAfterSeek = [&](u64 StartFrame, u32 PlayFirstTicks) {
        audio::AudioEngine Engine;
        REQUIRE(Engine.Initialize({}));
        const core::Result<audio::AudioStreamHandle> MusicOpened =
            Engine.OpenStreamFromPcm(Signal, Channels, audio::SoundCategory::Effects, "signal");
        if (!MusicOpened) {
            FAIL(MusicOpened.error().Message);
        }
        const audio::AudioStreamHandle Music = *MusicOpened;
        REQUIRE(Music.IsValid());
        Engine.SeekToFrame(Music, StartFrame);
        Engine.Play(Music);
        ReadTicks(Engine, PlayFirstTicks);
        Engine.SeekToFrame(Music, Target);
        CHECK(Engine.GetStreamCursorFrames(Music) == Target);
        return ReadTicks(Engine, 3u);
    };

    const std::vector<f32> FromStart = ReadAfterSeek(0u, 1u);
    const std::vector<f32> FromLater = ReadAfterSeek(TickFrames64 * 20u, 4u);
    const std::vector<f32> FromEarlier = ReadAfterSeek(5u, 0u);
    CHECK(FromStart == FromLater);
    CHECK(FromStart == FromEarlier);
    const std::span<const f32> Expected =
        std::span(Signal).subspan(static_cast<usize>(Target) * Channels, FromStart.size());
    CHECK(MaxAbsoluteDiff(FromStart, Expected) <= 1.0e-6f);
}

TEST_CASE("Audio Play with a delay starts the stream on the exact engine frame", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    const std::vector<f32> Signal = MakeSignal(TickFrames * 10u);
    const core::Result<audio::AudioStreamHandle> MusicOpened =
        Engine.OpenStreamFromPcm(Signal, Channels, audio::SoundCategory::Effects, "signal");
    if (!MusicOpened) {
        FAIL(MusicOpened.error().Message);
    }
    const audio::AudioStreamHandle Music = *MusicOpened;
    REQUIRE(Music.IsValid());
    ReadTicks(Engine, 1u);

    constexpr u64 Delay = TickFrames64 + 123u;
    Engine.Play(Music, Delay);
    const std::vector<f32> Out = ReadTicks(Engine, 3u);
    const usize DelayIndex = static_cast<usize>(Delay) * Channels;
    CHECK(std::all_of(Out.begin(), Out.begin() + static_cast<std::ptrdiff_t>(DelayIndex), [](f32 Sample) {
        return Sample == 0.0f;
    }));
    const std::span<const f32> Expected = std::span(Signal).first(Out.size() - DelayIndex);
    CHECK(MaxAbsoluteDiff(std::span(Out).subspan(DelayIndex), Expected) <= 1.0e-6f);
    CHECK(Engine.GetStreamCursorFrames(Music) == (TickFrames64 * 3u) - Delay);

    Engine.Pause(Music);
    Engine.SeekToFrame(Music, 0u);
    Engine.Play(Music);
    const std::vector<f32> Again = ReadTicks(Engine, 1u);
    CHECK(MaxAbsoluteDiff(Again, std::span(Signal).first(Again.size())) <= 1.0e-6f);
}

TEST_CASE("Audio engine decodes an in-memory WAV stream deterministically", "[audio]") {
    const std::vector<f32> Signal = MakeSignal(TickFrames * 6u);
    const std::vector<u8> Wav = EncodeWav16(Signal);

    const auto Decode = [&]() {
        audio::AudioEngine Engine;
        REQUIRE(Engine.Initialize({}));
        const core::Result<audio::AudioStreamHandle> MusicOpened =
            Engine.OpenStreamFromMemory(Wav, audio::SoundCategory::Effects, "signal.wav");
        if (!MusicOpened) {
            FAIL(MusicOpened.error().Message);
        }
        const audio::AudioStreamHandle Music = *MusicOpened;
        REQUIRE(Music.IsValid());
        CHECK(Engine.GetStreamLengthFrames(Music) == TickFrames64 * 6u);
        Engine.Play(Music);
        std::vector<f32> Out = ReadTicks(Engine, 6u);
        const std::vector<f32> After = ReadTicks(Engine, 2u);
        CHECK(MaxAbsoluteDiff(After, std::vector<f32>(After.size(), 0.0f)) == 0.0f);
        CHECK_FALSE(Engine.IsPlaying(Music));
        return Out;
    };
    const std::vector<f32> First = Decode();
    CHECK(MaxAbsoluteDiff(First, Signal) <= 1.0f / 16384.0f);
    CHECK(First == Decode());

    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    const std::vector<u8> Garbage(64u, 0x5Au);
    const core::Result<audio::AudioStreamHandle> GarbageStream =
        Engine.OpenStreamFromMemory(Garbage, audio::SoundCategory::Effects, "garbage");
    REQUIRE_FALSE(GarbageStream);
    CHECK(GarbageStream.error().Code == core::ErrorCode::InvalidData);
    CHECK_FALSE(GarbageStream.error().Message.empty());
    const core::Result<audio::AudioStreamHandle> Odd =
        Engine.OpenStreamFromPcm({0.0f, 0.0f, 0.0f}, 2u, audio::SoundCategory::Effects, "odd");
    REQUIRE_FALSE(Odd);
    CHECK(Odd.error().Code == core::ErrorCode::InvalidData);

    audio::AudioEngine Stopped;
    const core::Result<audio::AudioStreamHandle> Early =
        Stopped.OpenStreamFromPcm({0.0f, 0.0f}, 2u, audio::SoundCategory::Effects, "early");
    REQUIRE_FALSE(Early);
    CHECK(Early.error().Code == core::ErrorCode::Refused);
    const core::Result<void> BadConfig = Stopped.Initialize({.SampleRate = 0u});
    REQUIRE_FALSE(BadConfig);
    CHECK(BadConfig.error().Code == core::ErrorCode::InvalidData);
}
