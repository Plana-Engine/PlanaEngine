#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/AudioCooker.h"
#endif

// .paudio (Raw Opus) cooking and runtime playback. The test music is generated here: a quiet pad plus a
// sharp click every half second, so click positions can be measured after the lossy round trip.

#if defined(PLANA_HAS_COOKER)

namespace {

using namespace plana;

constexpr u32 SampleRate = 48000;
constexpr u64 SampleRate64 = SampleRate;
constexpr u64 TwelveSec = 12u * SampleRate64;
constexpr u32 TickFrames = 800;
constexpr u32 ClickSpacing = SampleRate / 2u;
// First click a little after the start so the encoder lookahead is exercised.
constexpr u32 FirstClick = 1000u;

[[nodiscard]] cooker::DecodedAudio MakeClickTrack(u32 Sec) {
    cooker::DecodedAudio Audio{};
    Audio.Channels = 2;
    const u64 Frames = static_cast<u64>(Sec) * SampleRate;
    Audio.Samples.resize(static_cast<usize>(Frames) * 2u);
    for (u64 Frame = 0; Frame < Frames; ++Frame) {
        const f64 Time = static_cast<f64>(Frame) / SampleRate;
        f64 Value = 0.05 * std::sin(2.0 * std::numbers::pi * 220.0 * Time);
        if (Frame >= FirstClick) {
            const u64 SinceClick = (Frame - FirstClick) % ClickSpacing;
            if (SinceClick < 96u) {
                Value += 0.8 * std::sin(2.0 * std::numbers::pi * 3000.0 * static_cast<f64>(SinceClick) / SampleRate);
            }
        }
        Audio.Samples[static_cast<usize>(Frame) * 2u] = static_cast<f32>(Value);
        Audio.Samples[(static_cast<usize>(Frame) * 2u) + 1u] = static_cast<f32>(Value);
    }
    return Audio;
}

[[nodiscard]] std::vector<f32> ReadTicks(audio::AudioEngine& Engine, u32 Ticks) {
    std::vector<f32> All;
    std::vector<f32> Tick(static_cast<usize>(TickFrames) * 2u);
    for (u32 Index = 0; Index < Ticks; ++Index) {
        REQUIRE(Engine.ReadFrames(TickFrames, Tick) == TickFrames);
        All.insert(All.end(), Tick.begin(), Tick.end());
    }
    return All;
}

// Frame where each click starts: the first left sample above Threshold after each expected click window opens.
[[nodiscard]] std::vector<i64> FindClicks(std::span<const f32> Interleaved, u64 Clicks) {
    std::vector<i64> Onsets;
    for (u64 Click = 0; Click < Clicks; ++Click) {
        const u64 Expected = FirstClick + (Click * ClickSpacing);
        const u64 Begin = Expected - std::min<u64>(Expected, 200u);
        i64 Found = -1;
        for (u64 Frame = Begin; Frame < Expected + 200u && (Frame * 2u) < Interleaved.size(); ++Frame) {
            if (std::abs(Interleaved[Frame * 2u]) > 0.3f) {
                Found = static_cast<i64>(Frame);
                break;
            }
        }
        Onsets.push_back(Found);
    }
    return Onsets;
}

struct CookedTrack {
    cooker::DecodedAudio Source;
    core::Result<cooker::CookedAudio> Cooked;
};

[[nodiscard]] const CookedTrack& GetTrack() {
    static const CookedTrack Track = [] {
        cooker::DecodedAudio Source = MakeClickTrack(12u);
        core::Result<cooker::CookedAudio> Cooked = cooker::CookAudioData(Source, core::Uuid{});
        return CookedTrack{.Source = std::move(Source), .Cooked = std::move(Cooked)};
    }();
    return Track;
}

[[nodiscard]] audio::AudioStreamHandle OpenTrack(audio::AudioEngine& Engine) {
    REQUIRE(Engine.Initialize({}));
    const core::Result<audio::AudioStreamHandle> MusicOpened =
        Engine.OpenStreamFromMemory(GetTrack().Cooked->ContainerBytes, "clicks");
    if (!MusicOpened) {
        FAIL(MusicOpened.error().Message);
    }
    const audio::AudioStreamHandle Music = *MusicOpened;
    REQUIRE(Music.IsValid());
    return Music;
}

}  // namespace

TEST_CASE("Cooked .paudio plays back with clicks on the same frames", "[audio][cooker]") {
    const CookedTrack& Track = GetTrack();
    if (!Track.Cooked) {
        FAIL(Track.Cooked.error().Message);
    }
    CHECK(Track.Cooked->TotalFrames == TwelveSec);
    CHECK(Track.Cooked->PreSkipSamples > 0u);
    CHECK(static_cast<u64>(Track.Cooked->PacketCount) * asset::PaudioOpusFramesPerPacket >= Track.Cooked->TotalFrames);
    // 160 kbps stereo: about 20 KB per second.
    CHECK(Track.Cooked->ContainerBytes.size() < 12ULL * 25000ULL);

    audio::AudioEngine Engine;
    const audio::AudioStreamHandle Music = OpenTrack(Engine);
    CHECK(Engine.GetStreamLengthFrames(Music) == Track.Cooked->TotalFrames);
    CHECK(Engine.Inspect()["streams"].Elements()[0]["source"] == "paudio");
    REQUIRE(Engine.Play(Music));
    const std::vector<f32> Played = ReadTicks(Engine, static_cast<u32>(TwelveSec / TickFrames));
    CHECK(Engine.GetStreamCursorFrames(Music) == Track.Cooked->TotalFrames);

    // Click onsets survive the Opus round trip on the exact frame.
    const u64 Clicks = (TwelveSec - FirstClick) / ClickSpacing;
    const std::vector<i64> Expected = FindClicks(Track.Source.Samples, Clicks);
    const std::vector<i64> Got = FindClicks(Played, Clicks);
    REQUIRE(Got.size() == Expected.size());
    for (usize Click = 0; Click < Got.size(); ++Click) {
        INFO("click " << Click << " expected " << Expected[Click] << " got " << Got[Click]);
        CHECK(Got[Click] == Expected[Click]);
    }

    // Overall fidelity.
    f64 Signal = 0.0;
    f64 Noise = 0.0;
    for (usize Index = 0; Index < Played.size(); ++Index) {
        Signal += static_cast<f64>(Track.Source.Samples[Index]) * Track.Source.Samples[Index];
        const f64 Diff = static_cast<f64>(Played[Index]) - Track.Source.Samples[Index];
        Noise += Diff * Diff;
    }
    const f64 SnrDb = 10.0 * std::log10(Signal / std::max(Noise, 1.0e-12));
    INFO("SNR " << SnrDb << " dB");
    CHECK(SnrDb > 20.0);

    // Past the end: silence and the stream stops.
    const std::vector<f32> After = ReadTicks(Engine, 2u);
    CHECK(std::ranges::all_of(After, [](f32 Sample) {
        return Sample == 0.0f;
    }));
    CHECK_FALSE(Engine.IsPlaying(Music));
}

TEST_CASE("A .paudio seek gives the same samples whatever the previous position", "[audio][cooker]") {
    REQUIRE(GetTrack().Cooked);
    constexpr u64 Target = (5u * SampleRate64) + 777u;

    const auto ReadAfterSeek = [&](u64 StartFrame, u32 PlayTicks) {
        audio::AudioEngine Engine;
        const audio::AudioStreamHandle Music = OpenTrack(Engine);
        REQUIRE(Engine.SeekToFrame(Music, StartFrame));
        REQUIRE(Engine.Play(Music));
        (void)ReadTicks(Engine, PlayTicks);
        REQUIRE(Engine.SeekToFrame(Music, Target));
        std::vector<f32> Out = ReadTicks(Engine, 30u);
        CHECK(Engine.GetStreamCursorFrames(Music) == Target + (30ULL * TickFrames));
        return Out;
    };
    const std::vector<f32> FromStart = ReadAfterSeek(0u, 3u);
    const std::vector<f32> FromLater = ReadAfterSeek(9u * SampleRate64, 10u);
    const std::vector<f32> FromJustBefore = ReadAfterSeek(Target - 100u, 1u);
    CHECK(FromStart == FromLater);
    CHECK(FromStart == FromJustBefore);

    // A seek lands where continuous playback would be, up to the codec's convergence after the pre-roll.
    audio::AudioEngine Engine;
    const audio::AudioStreamHandle Music = OpenTrack(Engine);
    REQUIRE(Engine.Play(Music));
    const std::vector<f32> Continuous = ReadTicks(Engine, static_cast<u32>((Target / TickFrames) + 31u));
    const usize Base = static_cast<usize>(Target) * 2u;
    f32 MaxDiff = 0.0f;
    for (usize Index = 0; Index < FromStart.size(); ++Index) {
        MaxDiff = std::max(MaxDiff, std::abs(FromStart[Index] - Continuous[Base + Index]));
    }
    INFO("max diff after seek " << MaxDiff);
    CHECK(MaxDiff < 0.05f);

    // Decoding is deterministic.
    audio::AudioEngine Again;
    const audio::AudioStreamHandle MusicAgain = OpenTrack(Again);
    REQUIRE(Again.Play(MusicAgain));
    CHECK(ReadTicks(Again, static_cast<u32>((Target / TickFrames) + 31u)) == Continuous);
}

TEST_CASE("Audio cooker writes a content-addressed .paudio and a manifest entry", "[audio][cooker]") {
    // 1 second of 44.1 kHz mono WAV: resampled to 48 kHz, kept mono.
    const std::filesystem::path Directory = test::MakeUniqueTemporaryPath("plana_audio_cook");
    std::filesystem::create_directories(Directory);
    const std::filesystem::path Wav = Directory / "tone.wav";
    {
        std::vector<u8> Bytes;
        const auto Put32 = [&](u32 Value) {
            for (u32 Shift = 0; Shift < 32u; Shift += 8u) {
                Bytes.push_back(static_cast<u8>((Value >> Shift) & 0xFFu));
            }
        };
        const auto Put16 = [&](u32 Value) {
            Bytes.push_back(static_cast<u8>(Value & 0xFFu));
            Bytes.push_back(static_cast<u8>((Value >> 8u) & 0xFFu));
        };
        const auto PutTag = [&](const char* Tag) {
            Bytes.insert(Bytes.end(), Tag, Tag + 4);
        };
        constexpr u32 Frames = 44100;
        PutTag("RIFF");
        Put32(36u + (Frames * 2u));
        PutTag("WAVE");
        PutTag("fmt ");
        Put32(16u);
        Put16(1u);
        Put16(1u);
        Put32(44100u);
        Put32(44100u * 2u);
        Put16(2u);
        Put16(16u);
        PutTag("data");
        Put32(Frames * 2u);
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            const f64 Value = 0.5 * std::sin(2.0 * std::numbers::pi * 440.0 * Frame / 44100.0);
            Put16(static_cast<u16>(static_cast<i16>(std::lround(Value * 32767.0))));
        }
        std::ofstream Out(Wav, std::ios::binary);
        Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
    }

    const std::filesystem::path Cooked = Directory / "cooked";
    const core::Result<cooker::AudioCookSummary> Summary = cooker::CookAudioFile(Wav.string(), Cooked.string());
    if (!Summary) {
        FAIL(Summary.error().Message);
    }
    CHECK(Summary->LogicalKey == "engine://music/tone");
    CHECK(Summary->Channels == 1u);
    CHECK(Summary->TotalFrames >= 47990u);
    CHECK(Summary->TotalFrames <= 48010u);
    CHECK(std::filesystem::exists(Cooked / (Summary->ContentHash.ToString() + ".passet")));

    // Closed before cooking again: Windows cannot replace a file that is still open.
    const core::Json Manifest = plana::test::ReadJsonFile(Cooked / "asset_manifest.json");
    REQUIRE(Manifest["assets"].Contains("engine://music/tone"));
    CHECK(Manifest["assets"]["engine://music/tone"]["kind"] == "Audio");
    CHECK(Manifest["assets"]["engine://music/tone"]["cooked_path"] == Summary->CookedRelativePath);

    // Cooking again is a no-op.
    const core::Result<cooker::AudioCookSummary> Again = cooker::CookAudioFile(Wav.string(), Cooked.string());
    if (!Again) {
        FAIL(Again.error().Message);
    }
    CHECK(Again->SkippedUpToDate);
    CHECK(Again->ContentHash == Summary->ContentHash);

    // The mono stream plays in the stereo engine.
    std::ifstream PassetIn(Cooked / (Summary->ContentHash.ToString() + ".passet"), std::ios::binary);
    std::vector<u8> Passet((std::istreambuf_iterator<char>(PassetIn)), std::istreambuf_iterator<char>());
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    const core::Result<audio::AudioStreamHandle> MusicOpened = Engine.OpenStreamFromMemory(std::move(Passet), "tone");
    if (!MusicOpened) {
        FAIL(MusicOpened.error().Message);
    }
    const audio::AudioStreamHandle Music = *MusicOpened;
    REQUIRE(Music.IsValid());
    REQUIRE(Engine.Play(Music));
    const std::vector<f32> Out = ReadTicks(Engine, 20u);
    f32 Peak = 0.0f;
    for (usize Frame = 0; Frame < Out.size() / 2u; ++Frame) {
        CHECK(Out[Frame * 2u] == Out[(Frame * 2u) + 1u]);
        Peak = std::max(Peak, std::abs(Out[Frame * 2u]));
    }
    CHECK(Peak > 0.4f);

    // A truncated container is rejected.
    std::vector<u8> Broken = GetTrack().Cooked->ContainerBytes;
    Broken.resize(Broken.size() / 2u);
    const core::Result<audio::AudioStreamHandle> BrokenStream =
        Engine.OpenStreamFromMemory(std::move(Broken), "broken");
    REQUIRE_FALSE(BrokenStream);
    CHECK(BrokenStream.error().Code == core::ErrorCode::InvalidData);

    // A packet count larger than the packet chunk can hold is rejected before anything is allocated for it.
    std::vector<u8> Inflated = GetTrack().Cooked->ContainerBytes;
    asset::AssetContainerHeader Header{};
    std::memcpy(&Header, Inflated.data(), sizeof(Header));
    bool Patched = false;
    for (u32 Chunk = 0; Chunk < Header.ChunkCount; ++Chunk) {
        const usize EntryOffset = sizeof(asset::AssetContainerHeader) + (Chunk * sizeof(asset::AssetChunkEntry));
        asset::AssetChunkEntry Entry{};
        std::memcpy(&Entry, Inflated.data() + EntryOffset, sizeof(Entry));
        if (Entry.ChunkId == asset::ChunkAudioPackets) {
            Entry.Param1 = 0xFFFFFFFFu;
            std::memcpy(Inflated.data() + EntryOffset, &Entry, sizeof(Entry));
            Patched = true;
        }
    }
    REQUIRE(Patched);
    const core::Result<audio::AudioStreamHandle> InflatedStream =
        Engine.OpenStreamFromMemory(std::move(Inflated), "inflated");
    REQUIRE_FALSE(InflatedStream);
    CHECK(InflatedStream.error().Message.find("claims") != std::string::npos);

    std::error_code Ec;
    std::filesystem::remove_all(Directory, Ec);
}

#endif
