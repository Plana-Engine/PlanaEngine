#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "plana/audio/AudioEngine.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// M8 A1: the runtime's `audio.update` system and the world::AudioClock resource. Headless, no GPU, no sound card.

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-audio-clock-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.EnableHotReload = false;
    return Config;
}

[[nodiscard]] u64 ClockFrames(runtime::Runtime& Engine) {
    const auto* const Clock = Engine.GetWorld().TryGetResource<world::AudioClock>();
    REQUIRE(Clock != nullptr);
    return Clock->Frames;
}

}  // namespace

TEST_CASE("Audio clock covers whole ticks and carries fractions", "[audio][m8]") {
    world::AudioClock Clock{};
    u64 Total = 0;
    for (u32 Tick = 0; Tick < 14400u; ++Tick) {
        const u64 Frames = Clock.TakeTickFrames(1.0 / 60.0);
        REQUIRE(Frames == 800u);
        Total += Frames;
    }
    CHECK(Total == 48000ULL * 240ULL);

    // 1/144 s is 333.33 frames: ticks take 333 or 334 and never drift.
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

TEST_CASE("Runtime advances the audio clock one tick of frames per fixed tick", "[runtime][audio][m8]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    REQUIRE(Engine.GetAudio().IsInitialized());
    CHECK(ClockFrames(Engine) == 0u);

    REQUIRE(Engine.StepFrames(10) == 10ULL);
    CHECK(ClockFrames(Engine) == 8000u);
    CHECK(Engine.GetAudio().GetClockFrames() == 8000u);

    // Paused ticks mix nothing; a single step mixes exactly one tick.
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    CHECK(ClockFrames(Engine) == 8000u);
    Engine.RequestSimulationStep(1);
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(ClockFrames(Engine) == 8800u);
    Engine.SetSimulationPaused(false);

    // Half simulation speed: half the frames per tick.
    Engine.GetTuning().GetEngineParamsMutable().SimulationSpeedScale = 0.5;
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(ClockFrames(Engine) == 8800u + (4u * 400u));
    Engine.GetTuning().GetEngineParamsMutable().SimulationSpeedScale = 1.0;

    // A playing stream advances with the clock.
    std::string Error;
    const audio::AudioStreamHandle Music =
        Engine.GetAudio().OpenStreamFromPcm(std::vector<f32>(48000ULL * 2ULL, 0.25f), 2u, "tone", Error);
    REQUIRE(Music.IsValid());
    REQUIRE(Engine.GetAudio().Play(Music));
    REQUIRE(Engine.StepFrames(6) == 6ULL);
    CHECK(Engine.GetAudio().GetStreamCursorFrames(Music) == 4800u);

    const nlohmann::json Json = Engine.Inspect();
    const nlohmann::json& Audio = Json["audio"];
    CHECK(Audio["initialized"].get<bool>());
    CHECK_FALSE(Audio["device_open"].get<bool>());
    CHECK(Audio["clock"]["frames"] == ClockFrames(Engine));
    CHECK(Audio["clock"]["sample_rate"] == 48000u);
    REQUIRE(Audio["streams"].size() == 1u);

    // audio.update is the first Input system, ahead of everything that reads the time.
    const nlohmann::json& InputStage = Json["systems"]["stages"]["Input"];
    REQUIRE_FALSE(InputStage.empty());
    CHECK(InputStage[0]["name"] == "audio.update");
    CHECK(InputStage[0]["run_count"].get<u64>() > 0u);

    Engine.Shutdown();
    CHECK_FALSE(Engine.GetAudio().IsInitialized());
    CHECK(Engine.GetWorld().TryGetResource<world::AudioClock>() == nullptr);
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Two identical runs end on the same audio clock and stream position", "[runtime][audio][m8]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const auto Run = [](u64& OutClock, u64& OutCursor) {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeConfig()));
        std::string Error;
        const audio::AudioStreamHandle Music =
            Engine.GetAudio().OpenStreamFromPcm(std::vector<f32>(48000ULL * 4ULL, 0.1f), 2u, "tone", Error);
        REQUIRE(Music.IsValid());
        REQUIRE(Engine.StepFrames(7) == 7ULL);
        REQUIRE(Engine.GetAudio().Play(Music));
        REQUIRE(Engine.StepFrames(30) == 30ULL);
        REQUIRE(Engine.GetAudio().SeekToFrame(Music, 12345u));
        REQUIRE(Engine.StepFrames(11) == 11ULL);
        OutClock = ClockFrames(Engine);
        OutCursor = Engine.GetAudio().GetStreamCursorFrames(Music);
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
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
