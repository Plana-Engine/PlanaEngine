// Spatial mixing of one-shot sounds: the distance and side math (plana/audio/SpatialMix.h) and what the mixer does
// with the gain and pan it gives (AudioEngine::SetStreamMix), offline and sample-exact.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <span>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/audio/SpatialMix.h"

using namespace plana;

TEST_CASE("A sound is full up close, fades with distance and is silent from its max distance", "[audio]") {
    const audio::SpatialAttenuation Attenuation{.MinDistanceM = 1.0f, .MaxDistanceM = 11.0f};
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -0.5f}, Attenuation).Gain == 1.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -1.0f}, Attenuation).Gain == 1.0f);
    // Inverse distance (1/2) times the fade to the max distance (9/10).
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -2.0f}, Attenuation).Gain == Catch::Approx(0.45f));
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -6.0f}, Attenuation).Gain == Catch::Approx(1.0f / 12.0f));
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, -11.0f}, Attenuation).Gain == 0.0f);
    CHECK(audio::ComputeSpatialMix({0.0f, 0.0f, 20.0f}, Attenuation).Gain == 0.0f);
    // A zero min distance still has a full-volume core.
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
    // A constant 0.5 in both channels.
    const core::Result<audio::AudioStreamHandle> Opened =
        Engine.OpenStreamFromPcm(std::vector<f32>(Samples, 0.5f), 2u, "constant");
    REQUIRE(Opened);
    REQUIRE(Engine.SetStreamMix(*Opened, 0.5f, 1.0f));
    REQUIRE(Engine.Play(*Opened));
    std::vector<f32> Mixed(Samples, 0.0f);
    REQUIRE(Engine.ReadFrames(Frames, Mixed) == Frames);
    // Late frames, after any smoothing: the left side is gone and the right plays at half.
    CHECK(Mixed[LastLeft] == Catch::Approx(0.0f).margin(1.0e-6));
    CHECK(Mixed[LastLeft + 1u] == Catch::Approx(0.25f).margin(1.0e-6));
    const core::Json Streams = Engine.Inspect()["streams"];
    REQUIRE(Streams.Size() == 1u);
    CHECK(Streams[usize{0}]["gain"].AsF32() == 0.5f);
    CHECK(Streams[usize{0}]["pan"].AsF32() == 1.0f);
    CHECK_FALSE(Engine.SetStreamMix(audio::AudioStreamHandle{.Value = 999u}, 1.0f, 0.0f));

    // The mix that reaches past its last frame finds its end.
    CHECK_FALSE(Engine.IsAtEnd(*Opened));
    REQUIRE(Engine.ReadFrames(Frames, Mixed) == Frames);
    CHECK(Engine.IsAtEnd(*Opened));
    Engine.Shutdown();
}
