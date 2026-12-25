#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::MakeHeadlessConfig("plana-audio-clock-test");
}

[[nodiscard]] u64 ClockFrames(runtime::Runtime& Engine) {
    const auto* const Clock = Engine.GetWorld().TryGetResource<world::AudioClock>();
    REQUIRE(Clock != nullptr);
    return Clock->Frames;
}

}  // namespace

TEST_CASE("Audio clock covers whole ticks and carries fractions", "[runtime][audio]") {
    world::AudioClock Clock{};
    u64 Total = 0;
    for (u32 Tick = 0; Tick < 14400u; ++Tick) {
        const u64 Frames = Clock.TakeTickFrames(1.0 / 60.0);
        REQUIRE(Frames == 800u);
        Total += Frames;
    }
    CHECK(Total == 48000ULL * 240ULL);

    world::AudioClock Odd{};
    u64 OddTotal = 0;
    for (u32 Tick = 0; Tick < 1440u; ++Tick) {
        const u64 Frames = Odd.TakeTickFrames(1.0 / 144.0);
        CHECK((Frames == 333u || Frames == 334u));
        OddTotal += Frames;
    }
    CHECK(OddTotal == 480000u);
    CHECK(Odd.TakeTickFrames(0.0) == 0u);
}

TEST_CASE("Runtime advances the audio clock one tick of frames per fixed tick", "[runtime][audio]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    REQUIRE(Engine.GetAudioEngine().IsInitialized());
    CHECK(ClockFrames(Engine) == 0u);

    REQUIRE(Engine.StepFrames(10) == 10ULL);
    CHECK(ClockFrames(Engine) == 8000u);
    CHECK(Engine.GetAudioEngine().GetClockFrames() == 8000u);

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    CHECK(ClockFrames(Engine) == 8000u);
    Engine.RequestSimulationStep(1);
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(ClockFrames(Engine) == 8800u);
    Engine.SetSimulationPaused(false);

    Engine.SetPlaySpeed(0.5);
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(ClockFrames(Engine) == 8800u + (4u * 400u));
    Engine.SetPlaySpeed(1.0);

    const core::Result<audio::AudioStreamHandle> MusicOpened =
        Engine.GetAudioEngine()
            .OpenStreamFromPcm(std::vector<f32>(48000ULL * 2ULL, 0.25f), 2u, audio::SoundCategory::Effects, "tone");
    if (!MusicOpened) {
        FAIL(MusicOpened.error().Message);
    }
    const audio::AudioStreamHandle Music = *MusicOpened;
    REQUIRE(Music.IsValid());
    Engine.GetAudioEngine().Play(Music);
    REQUIRE(Engine.StepFrames(6) == 6ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCursorFrames(Music) == 4800u);

    const core::Json Json = Engine.Inspect();
    const core::Json& Audio = Json["audio"];
    CHECK(Audio["initialized"] == true);
    CHECK(Audio["device_open"] == false);
    CHECK(Audio["clock"]["frames"] == ClockFrames(Engine));
    CHECK(Audio["clock"]["sample_rate"] == 48000u);
    REQUIRE(Audio["streams"].Size() == 1u);

    const core::Json& InputStage = Json["systems"]["stages"]["Input"];
    REQUIRE(InputStage.Size() > 1u);
    CHECK(InputStage[1]["name"] == "audio.update");
    CHECK(plana::test::ValueOf(InputStage[1]["run_count"].AsU64()) > 0u);

    Engine.Shutdown();
    CHECK_FALSE(Engine.GetAudioEngine().IsInitialized());
    CHECK(Engine.GetWorld().TryGetResource<world::AudioClock>() == nullptr);
}

TEST_CASE("Two identical runs end on the same audio clock and stream position", "[runtime][audio]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const auto Run = [](u64& OutClock, u64& OutCursor) {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeConfig()));
        const core::Result<audio::AudioStreamHandle> MusicOpened =
            Engine.GetAudioEngine()
                .OpenStreamFromPcm(std::vector<f32>(48000ULL * 4ULL, 0.1f), 2u, audio::SoundCategory::Effects, "tone");
        if (!MusicOpened) {
            FAIL(MusicOpened.error().Message);
        }
        const audio::AudioStreamHandle Music = *MusicOpened;
        REQUIRE(Music.IsValid());
        REQUIRE(Engine.StepFrames(7) == 7ULL);
        Engine.GetAudioEngine().Play(Music);
        REQUIRE(Engine.StepFrames(30) == 30ULL);
        Engine.GetAudioEngine().SeekToFrame(Music, 12345u);
        REQUIRE(Engine.StepFrames(11) == 11ULL);
        OutClock = ClockFrames(Engine);
        OutCursor = Engine.GetAudioEngine().GetStreamCursorFrames(Music);
        Engine.Shutdown();
    };
    u64 ClockA = 0;
    u64 CursorA = 0;
    u64 ClockB = 0;
    u64 CursorB = 0;
    Run(ClockA, CursorA);
    Run(ClockB, CursorB);
    CHECK(ClockA == 48ULL * 800ULL);
    CHECK(ClockA == ClockB);
    CHECK(CursorA == 12345u + (11u * 800u));
    CHECK(CursorA == CursorB);
}
