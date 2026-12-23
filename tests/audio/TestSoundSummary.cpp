#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/audio/SoundSummary.h"
#include "plana/core/Types.h"

using namespace plana;
using Catch::Approx;

namespace {

constexpr u32 SampleRate = 48000;

std::vector<f32> MakeTone(f64 Hz, f64 LeftGain, f64 RightGain, f64 DurationSec) {
    const auto Frames = static_cast<usize>(DurationSec * SampleRate);
    std::vector<f32> Samples(Frames * 2u);
    for (usize Frame = 0; Frame < Frames; ++Frame) {
        const f64 Wave = std::sin(2.0 * std::numbers::pi * Hz * static_cast<f64>(Frame) / SampleRate);
        Samples[Frame * 2u] = static_cast<f32>(Wave * LeftGain);
        Samples[(Frame * 2u) + 1u] = static_cast<f32>(Wave * RightGain);
    }
    return Samples;
}

}  // namespace

TEST_CASE("A sound summary tells how loud a tone is and which side it comes from", "[audio][summary]") {
    const audio::SoundSummary Both = audio::SummarizeSound(MakeTone(1000.0, 1.0, 1.0, 1.0), SampleRate);
    CHECK(Both.PeakDb == Approx(0.0).margin(0.01));
    CHECK(Both.LoudnessDb == Approx(-3.01).margin(0.02));
    CHECK(Both.Balance == Approx(0.0).margin(1e-6));
    CHECK(Both.SilentSec == Approx(0.0));
    CHECK(Both.ClippedSamples == 0u);
    CHECK(Both.Levels.size() == 4u);

    CHECK(audio::SummarizeSound(MakeTone(1000.0, 0.5, 0.0, 0.5), SampleRate).Balance == Approx(-1.0));
    CHECK(audio::SummarizeSound(MakeTone(1000.0, 0.0, 0.5, 0.5), SampleRate).Balance == Approx(1.0));
    CHECK(audio::SummarizeSound(MakeTone(1000.0, 1.5, 1.5, 0.5), SampleRate).ClippedSamples > 1000u);
}

TEST_CASE("A sound summary tells low, middle and high sounds apart", "[audio][summary]") {
    CHECK(audio::SummarizeSound(MakeTone(60.0, 0.5, 0.5, 0.5), SampleRate).LowShare > 0.6);
    CHECK(audio::SummarizeSound(MakeTone(1000.0, 0.5, 0.5, 0.5), SampleRate).MiddleShare > 0.6);
    CHECK(audio::SummarizeSound(MakeTone(12000.0, 0.5, 0.5, 0.5), SampleRate).HighShare > 0.6);
}

TEST_CASE("A sound summary finds the silent part and when it starts", "[audio][summary]") {
    std::vector<f32> Samples = MakeTone(1000.0, 0.5, 0.5, 0.5);
    Samples.resize(Samples.size() * 2u, 0.0f);
    const audio::SoundSummary Half = audio::SummarizeSound(Samples, SampleRate);
    CHECK(Half.SilentSec == Approx(0.5));
    REQUIRE(Half.Levels.size() == 4u);
    CHECK(Half.Levels[1].LoudnessDb > audio::SilenceDb);
    CHECK(Half.Levels[2].StartSec == Approx(0.5));
    CHECK(Half.Levels[2].LoudnessDb < audio::SilenceDb);

    const audio::SoundSummary Nothing = audio::SummarizeSound({}, SampleRate);
    CHECK(Nothing.Levels.empty());
    CHECK(Nothing.PeakDb < audio::SilenceDb);
}

TEST_CASE("Recorded samples are the mix, also while another reader takes it", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({.SampleRate = SampleRate}));
    const core::Result<audio::AudioStreamHandle> Opened =
        Engine.OpenStreamFromPcm(MakeTone(1000.0, 0.5, 0.25, 0.1), 2u, audio::SoundCategory::Effects, "tone");
    REQUIRE(Opened);
    Engine.Play(*Opened);
    std::vector<f32> Mixed(2000u);
    Engine.StartSampleRecording();
    Engine.ReadFrames(1000u, Mixed);
    CHECK(Engine.TakeRecordedSamples() == Mixed);
    Engine.ReadFrames(1000u, Mixed);
    CHECK(Engine.TakeRecordedSamples().empty());
    Engine.Shutdown();
}
