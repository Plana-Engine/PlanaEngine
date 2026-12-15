#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Json.h"
#include "plana/core/Timer.h"

namespace {

using namespace plana;

constexpr u32 TickFrames = 800;  // One 60 Hz tick at 48 kHz.
constexpr u32 DevicePeriodFrames = 480;  // A typical 10 ms device period.

[[nodiscard]] std::vector<f32> MakeRamp(u32 Frames) {
    std::vector<f32> Samples(static_cast<usize>(Frames) * 2u);
    for (usize Index = 0; Index < Samples.size(); ++Index) {
        Samples[Index] = static_cast<f32>(Index % 997u) / 997.0f;
    }
    return Samples;
}

struct PacingRun {
    u64 UnderrunFrames = 0;
    f64 MinMeanBuffered = 1e30;
    f64 MaxMeanBuffered = 0.0;
};

[[nodiscard]] PacingRun SimulateWindowMode(f64 DeviceDrift, bool Paced, f64 Sec, f64 SettleSec) {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    const audio::AudioPacerConfig Pacer{};
    Engine.EnableOutputRing(9600);
    std::vector<f32> Silence(static_cast<usize>(Pacer.TargetBufferedFrames) * 2u, 0.0f);
    (void)Engine.ReadFrames(Pacer.TargetBufferedFrames, Silence);
    std::vector<f32> Device(static_cast<usize>(DevicePeriodFrames) * 2u);

    core::FixedTimestepStepper Stepper(1.0 / 60.0);
    PacingRun Run{};
    f64 WallSec = 0.0;
    f64 DeviceFramesOwed = 0.0;
    f64 SecondSum = 0.0;
    u64 SecondSamples = 0;
    f64 NextSecond = 1.0;
    u32 Lcg = 12345u;
    while (WallSec < Sec) {
        Lcg = (Lcg * 1664525u) + 1013904223u;
        const f64 FrameSec = (1.0 / 60.0) + ((static_cast<f64>(Lcg >> 8u) / 16777216.0) - 0.5) * 0.004;
        const f64 Scale = Paced ? audio::ComputeAudioPaceScale(Engine.GetOutputBufferedFrames(), Pacer) : 1.0;
        const core::FixedStepResult Step = Stepper.Advance(FrameSec * Scale);
        for (u32 Tick = 0; Tick < Step.Ticks; ++Tick) {
            (void)Engine.ReadFrames(TickFrames, {});
        }
        DeviceFramesOwed += FrameSec * 48000.0 * (1.0 + DeviceDrift);
        while (DeviceFramesOwed >= DevicePeriodFrames) {
            DeviceFramesOwed -= DevicePeriodFrames;
            (void)Engine.PullOutputFrames(DevicePeriodFrames, Device);
            SecondSum += static_cast<f64>(Engine.GetOutputBufferedFrames());
            ++SecondSamples;
        }
        WallSec += FrameSec;
        if (WallSec >= NextSecond) {
            const f64 Mean = SecondSum / static_cast<f64>(std::max<u64>(SecondSamples, 1u));
            if (WallSec >= SettleSec) {
                Run.MinMeanBuffered = std::min(Run.MinMeanBuffered, Mean);
                Run.MaxMeanBuffered = std::max(Run.MaxMeanBuffered, Mean);
            }
            SecondSum = 0.0;
            SecondSamples = 0;
            NextSecond += 1.0;
        }
    }
    Run.UnderrunFrames = Engine.GetOutputUnderrunFrames();
    CHECK(Engine.GetOutputOverflowFrames() == 0u);
    if (Run.UnderrunFrames == 0u) {
        CHECK(Engine.GetClockFrames() - Engine.GetOutputPlayedFrames() == Engine.GetOutputBufferedFrames());
    }
    return Run;
}

}  // namespace

TEST_CASE("Audio output ring hands mixed frames to the device in order", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    CHECK_FALSE(Engine.IsDeviceRunning());
    const std::vector<f32> Signal = MakeRamp(4000);
    const core::Result<audio::AudioStreamHandle> StreamOpened = Engine.OpenStreamFromPcm(Signal, 2, "ramp");
    if (!StreamOpened) {
        FAIL(StreamOpened.error().Message);
    }
    const audio::AudioStreamHandle Stream = *StreamOpened;
    REQUIRE(Stream.IsValid());
    REQUIRE(Engine.Play(Stream));
    Engine.EnableOutputRing(2000);

    std::vector<f32> Mixed(static_cast<usize>(TickFrames) * 2u);
    std::vector<f32> Expected;
    for (u32 Tick = 0; Tick < 2u; ++Tick) {
        CHECK(Engine.ReadFrames(TickFrames, Mixed) == TickFrames);
        Expected.insert(Expected.end(), Mixed.begin(), Mixed.end());
    }
    CHECK(Engine.GetOutputBufferedFrames() == 1600u);
    CHECK(Engine.ReadFrames(TickFrames, Mixed) == TickFrames);
    Expected.insert(Expected.end(), Mixed.begin(), Mixed.begin() + 800);
    CHECK(Engine.GetOutputBufferedFrames() == 2000u);
    CHECK(Engine.GetOutputOverflowFrames() == 400u);

    std::vector<f32> Played(4800u, 1.0f);
    CHECK(Engine.PullOutputFrames(2400, Played) == 2000u);
    CHECK(std::equal(Expected.begin(), Expected.end(), Played.begin()));
    CHECK(std::all_of(Played.begin() + 4000, Played.end(), [](f32 Sample) {
        return Sample == 0.0f;
    }));
    CHECK(Engine.GetOutputPlayedFrames() == 2400u);
    CHECK(Engine.GetOutputUnderrunFrames() == 400u);
    CHECK(Engine.GetClockFrames() == 2400u);

    const core::Json Json = Engine.Inspect();
    CHECK(Json["output"] == "ring");
    CHECK(Json["output_ring"]["underrun_frames"] == 400u);
    CHECK(Json["output_ring"]["overflow_frames"] == 400u);

    Engine.DisableOutputRing();
    CHECK(Engine.ReadFrames(TickFrames, Mixed) == TickFrames);
    CHECK(Engine.GetOutputBufferedFrames() == 0u);
}

TEST_CASE("Suspended output queues nothing and resumes at the target latency", "[audio]") {
    audio::AudioEngine Engine;
    REQUIRE(Engine.Initialize({}));
    Engine.EnableOutputRing(9600);
    CHECK_FALSE(Engine.IsOutputSuspended());
    (void)Engine.ReadFrames(TickFrames, {});
    CHECK(Engine.GetOutputBufferedFrames() == TickFrames);

    Engine.SetOutputSuspended(true, 2400);
    CHECK(Engine.IsOutputSuspended());
    for (u32 Tick = 0; Tick < 10u; ++Tick) {
        (void)Engine.ReadFrames(TickFrames / 2u, {});
    }
    CHECK(Engine.GetClockFrames() == TickFrames + (5u * TickFrames));
    CHECK(Engine.GetOutputBufferedFrames() == TickFrames);
    CHECK(Engine.GetOutputOverflowFrames() == 0u);
    std::vector<f32> Device(static_cast<usize>(TickFrames) * 2u);
    (void)Engine.PullOutputFrames(TickFrames, Device);
    CHECK(Engine.GetOutputBufferedFrames() == 0u);

    Engine.SetOutputSuspended(false, 2400);
    CHECK(Engine.GetOutputBufferedFrames() == 2400u);
    CHECK(Engine.GetOutputRefillFrames() == 2400u);
    (void)Engine.ReadFrames(TickFrames, {});
    CHECK(Engine.GetOutputBufferedFrames() == 2400u + TickFrames);
    Engine.SetOutputSuspended(true, 2400);
    Engine.SetOutputSuspended(false, 2400);
    CHECK(Engine.GetOutputRefillFrames() == 2400u);
    const core::Json Json = Engine.Inspect();
    CHECK_FALSE(Json["output_ring"]["suspended"].AsBool().value_or(false));
    CHECK(Json["output_ring"]["refill_frames"] == 2400u);
}

TEST_CASE("Audio pace scale steers the ring toward its target level", "[audio]") {
    const audio::AudioPacerConfig Config{};
    CHECK(audio::ComputeAudioPaceScale(Config.TargetBufferedFrames, Config) == 1.0);
    CHECK(audio::ComputeAudioPaceScale(0, Config) > 1.0);  // Ring draining: run ticks faster.
    CHECK(audio::ComputeAudioPaceScale(Config.TargetBufferedFrames * 4ULL, Config) < 1.0);
    CHECK(audio::ComputeAudioPaceScale(0, Config) <= 1.0 + Config.MaxAdjust);
    CHECK(audio::ComputeAudioPaceScale(1000000, Config) >= 1.0 - Config.MaxAdjust);

    const audio::AudioPacerConfig DeadZone{.DeadZoneFrames = TickFrames};
    const u64 Target = DeadZone.TargetBufferedFrames;
    CHECK(audio::ComputeAudioPaceScale(Target - TickFrames, DeadZone) == 1.0);
    CHECK(audio::ComputeAudioPaceScale(Target + TickFrames, DeadZone) == 1.0);
    const f64 JustOutside = audio::ComputeAudioPaceScale(Target - TickFrames - 24u, DeadZone);
    CHECK(JustOutside > 1.0);
    CHECK(JustOutside < 1.001);
}

TEST_CASE("Audio ring target holds three ticks at slow tick rates and 50 ms at fast ones", "[audio]") {
    CHECK(audio::ComputeTargetBufferedFrames(1.0 / 60.0) == 2400u);
    CHECK(audio::ComputeTargetBufferedFrames(1.0 / 30.0) == 4800u);
    CHECK(audio::ComputeTargetBufferedFrames(1.0 / 20.0) == 7200u);
    CHECK(audio::ComputeTargetBufferedFrames(1.0 / 120.0) == audio::MinTargetBufferedFrames);
    CHECK(audio::ComputeTargetBufferedFrames(0.0) == audio::MinTargetBufferedFrames);
    CHECK(audio::MinTargetBufferedFrames == 2400u);
}

TEST_CASE("Device clock paces ticks: 4 minutes stay within one tick of the target latency", "[audio]") {
    static constexpr std::array<f64, 3> Drifts = {-0.005, 0.0, 0.005};
    const audio::AudioPacerConfig Pacer{};
    for (const f64 Drift : Drifts) {
        const PacingRun Run = SimulateWindowMode(Drift, true, 240.0, 10.0);
        INFO(
            "drift " << Drift << ": per-second mean buffered " << Run.MinMeanBuffered << ".." << Run.MaxMeanBuffered
                     << ", underrun " << Run.UnderrunFrames
        );
        CHECK(Run.UnderrunFrames == 0u);
        CHECK(Run.MinMeanBuffered >= static_cast<f64>(Pacer.TargetBufferedFrames - TickFrames));
        CHECK(Run.MaxMeanBuffered <= static_cast<f64>(Pacer.TargetBufferedFrames + TickFrames));
    }

    const PacingRun Unpaced = SimulateWindowMode(0.005, false, 240.0, 10.0);
    CHECK(Unpaced.UnderrunFrames > 0u);
}
