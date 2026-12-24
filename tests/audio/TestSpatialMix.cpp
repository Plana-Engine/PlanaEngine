#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/audio/SpatialMix.h"

using namespace plana;

TEST_CASE("A sound is full up close, fades with distance and is silent from its max distance", "[audio]") {
    const audio::SpatialAttenuation Attenuation{.MinDistanceM = 1.0f, .MaxDistanceM = 11.0f};
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -0.5f}, Attenuation).Gain == 1.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -1.0f}, Attenuation).Gain == 1.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -2.0f}, Attenuation).Gain == Catch::Approx(0.45f));
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -6.0f}, Attenuation).Gain == Catch::Approx(1.0f / 12.0f));
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -11.0f}, Attenuation).Gain == 0.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, 20.0f}, Attenuation).Gain == 0.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, 0.0f}, {.MinDistanceM = 0.0f, .MaxDistanceM = 5.0f}).Gain == 1.0f);
}

TEST_CASE("A sound pans by how far to the side it is, never by front, back or height", "[audio]") {
    const audio::SpatialAttenuation Attenuation{};
    CHECK(audio::ComputeSpatialMix({3.0f, 0.0f, 0.0f}, Attenuation).Pan == 1.0f);
    CHECK(audio::ComputeSpatialMix({-3.0f, 0.0f, 0.0f}, Attenuation).Pan == -1.0f);
    CHECK(audio::ComputeSpatialMix({3.0f, 0.0f, -4.0f}, Attenuation).Pan == Catch::Approx(0.6f));
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -4.0f}, Attenuation).Pan == 0.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, 4.0f}, Attenuation).Pan == 0.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 4.0f, 0.0f}, Attenuation).Pan == 0.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, 0.0f}, Attenuation).Pan == 0.0f);

    CHECK(audio::DecibelsToGain(0.0f) == 1.0f);
    CHECK(audio::DecibelsToGain(-20.0f) == Catch::Approx(0.1f));
}

TEST_CASE("The mixer plays a stream at its gain and turns the far side down by its pan", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    constexpr u32 Frames = 800;
    constexpr usize Samples = usize{Frames} * 2u;
    constexpr usize LastLeft = (usize{Frames} - 1u) * 2u;
    const core::Result<audio::AudioStreamHandle> Opened =
        Engine.OpenStreamFromPcm(std::vector<f32>(Samples, 0.5f), 2u, audio::SoundCategory::Effects, "constant");
    REQUIRE(Opened);
    Engine.SetStreamMix(*Opened, 0.5f, 1.0f);
    Engine.Play(*Opened);
    std::vector<f32> Mixed(Samples, 0.0f);
    REQUIRE(Engine.ReadFrames(Frames, Mixed) == Frames);
    CHECK(Mixed[LastLeft] == Catch::Approx(0.0f).margin(1.0e-6));
    CHECK(Mixed[LastLeft + 1u] == Catch::Approx(0.25f).margin(1.0e-6));
    const core::Json Streams = Engine.Inspect()["streams"];
    REQUIRE(Streams.Size() == 1u);
    CHECK(Streams[usize{0}]["gain"].AsF32() == 0.5f);
    CHECK(Streams[usize{0}]["pan"].AsF32() == 1.0f);
    Engine.SetStreamMix(audio::AudioStreamHandle{.Value = 999u}, 1.0f, 0.0f);
    CHECK(Engine.Inspect()["streams"] == Streams);

    CHECK_FALSE(Engine.IsAtEnd(*Opened));
    REQUIRE(Engine.ReadFrames(Frames, Mixed) == Frames);
    CHECK(Engine.IsAtEnd(*Opened));
    Engine.Shutdown();
}

TEST_CASE("A category gain turns its own streams down and the master gain all of them", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    constexpr u32 Frames = 800;
    const auto Open = [&Engine](f32 Value, audio::SoundCategory Category) {
        const core::Result<audio::AudioStreamHandle> Opened =
            Engine.OpenStreamFromPcm(std::vector<f32>(usize{Frames} * 8u, Value), 2u, Category, "constant");
        REQUIRE(Opened);
        Engine.Play(*Opened);
        return *Opened;
    };
    const auto MixedLevel = [&Engine] {
        std::vector<f32> Mixed(usize{Frames} * 2u, 0.0f);
        REQUIRE(Engine.ReadFrames(Frames, Mixed) == Frames);
        return Mixed.back();
    };
    Engine.SetCategoryGain(audio::SoundCategory::Music, 0.5f);
    const audio::AudioStreamHandle Music = Open(0.4f, audio::SoundCategory::Music);
    Open(0.1f, audio::SoundCategory::Effects);
    CHECK(MixedLevel() == Catch::Approx(0.3f));
    Engine.SetStreamMix(Music, 0.5f, 0.0f);
    CHECK(MixedLevel() == Catch::Approx(0.2f));
    Engine.SetCategoryGain(audio::SoundCategory::Music, 0.0f);
    CHECK(MixedLevel() == Catch::Approx(0.1f));
    Engine.SetMasterGain(0.5f);
    CHECK(MixedLevel() == Catch::Approx(0.05f));
    Engine.Shutdown();
}

TEST_CASE("A low-pass filter muffles a stream: a high tone fades, a low one passes", "[audio]") {
    const auto Loudness = [](f32 PitchHz, f32 CutoffHz) {
        audio::AudioEngine Engine;
        REQUIRE(Engine.Initialize({}));
        constexpr u32 Frames = 4800;
        std::vector<f32> Tone(usize{Frames} * 2u, 0.0f);
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            const f32 Value =
                0.5f * std::sin(2.0f * std::numbers::pi_v<f32> * PitchHz * static_cast<f32>(Frame) / 48000.0f);
            Tone[usize{Frame} * 2u] = Value;
            Tone[(usize{Frame} * 2u) + 1u] = Value;
        }
        const core::Result<audio::AudioStreamHandle> Opened =
            Engine.OpenStreamFromPcm(std::move(Tone), 2u, audio::SoundCategory::Effects, "tone");
        REQUIRE(Opened);
        if (CutoffHz > 0.0f) {
            Engine.SetStreamLowPass(*Opened, CutoffHz);
            CHECK(Engine.Inspect()["streams"][usize{0}]["low_pass_hz"].AsF32() == CutoffHz);
        }
        Engine.Play(*Opened);
        std::vector<f32> Mixed(usize{Frames} * 2u, 0.0f);
        REQUIRE(Engine.ReadFrames(Frames, Mixed) == Frames);
        f64 Sum = 0.0;
        constexpr u32 Half = Frames / 2u;
        for (usize Frame = Half; Frame < Frames; ++Frame) {
            Sum += static_cast<f64>(Mixed[Frame * 2u]) * static_cast<f64>(Mixed[Frame * 2u]);
        }
        Engine.Shutdown();
        return std::sqrt(Sum / static_cast<f64>(Half));
    };
    const f64 HighOpen = Loudness(8000.0f, 0.0f);
    CHECK(HighOpen > 0.3);
    CHECK(Loudness(8000.0f, 500.0f) < HighOpen * 0.05);
    CHECK(Loudness(100.0f, 500.0f) > Loudness(100.0f, 0.0f) * 0.9);

    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    Engine.SetStreamLowPass(audio::AudioStreamHandle{.Value = 999u}, 500.0f);
    CHECK(Engine.Inspect()["streams"].IsEmpty());
    Engine.Shutdown();
}

TEST_CASE("The effects bus adds a room tail that lasts as long as its decay, and nothing when it is dry", "[audio]") {
    const auto TailEnergy = [](f32 DecaySec, f32 WetGain, f32 FromSec, f32 ToSec) {
        audio::AudioEngine Engine;
        REQUIRE(Engine.Initialize({}));
        constexpr u32 Frames = 48000;
        std::vector<f32> Click(usize{Frames} * 2u, 0.0f);
        Click[0] = 1.0f;
        Click[1] = 1.0f;
        const core::Result<audio::AudioStreamHandle> Opened =
            Engine.OpenStreamFromPcm(std::move(Click), 2u, audio::SoundCategory::Effects, "click");
        REQUIRE(Opened);
        Engine.SetStreamThroughEffects(*Opened);
        Engine.SetEffectsReverb(DecaySec, WetGain);
        Engine.Play(*Opened);
        std::vector<f32> Mixed(usize{Frames} * 2u, 0.0f);
        REQUIRE(Engine.ReadFrames(Frames, Mixed) == Frames);
        const core::Json Reverb = Engine.Inspect()["effects_reverb"];
        CHECK(Reverb["wet_gain"].AsF32() == WetGain);
        CHECK(Engine.Inspect()["streams"][usize{0}]["through_effects"] == true);
        f64 Energy = 0.0;
        const auto From = static_cast<usize>(FromSec * 48000.0f);
        const auto To = static_cast<usize>(ToSec * 48000.0f);
        for (usize Frame = From; Frame < To; ++Frame) {
            Energy += static_cast<f64>(Mixed[Frame * 2u]) * static_cast<f64>(Mixed[Frame * 2u]);
        }
        Engine.Shutdown();
        return Energy;
    };
    CHECK(TailEnergy(1.0f, 0.0f, 0.01f, 1.0f) == 0.0);
    const f64 LongTail = TailEnergy(2.0f, 1.0f, 0.4f, 0.6f);
    const f64 ShortTail = TailEnergy(0.2f, 1.0f, 0.4f, 0.6f);
    CHECK(LongTail > 1.0e-4);
    CHECK(ShortTail < LongTail * 1.0e-3);
}
