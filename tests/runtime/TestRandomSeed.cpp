#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct SampleEngine {
    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;

    explicit SampleEngine(std::optional<u64> RandomSeed) {
        runtime::RuntimeConfig Config =
            test::MakeHeadlessConfig("random_seed", "game://scenes/third_person_sample.scene.json");
        Config.GameModule = &Module;
        Config.RandomSeed = RandomSeed;
        REQUIRE(Engine.Initialize(Config));
    }
    ~SampleEngine() {
        Engine.Shutdown();
    }
    SampleEngine(const SampleEngine&) = delete;
    SampleEngine& operator=(const SampleEngine&) = delete;

    [[nodiscard]] u64 GetSeed() const {
        return Engine.GetWorld().GetDeterministicSeed();
    }

    void WalkForward(u64 Frames) {
        for (u64 Index = 0; Index < Frames; ++Index) {
            platform::InputFrame Frame{};
            Frame.DeltaSec = 1.0f / 60.0f;
            Frame.SetKeyDown(platform::KeyCode::KeyW, true);
            Engine.GetPlatform().InjectInput(Frame);
        }
        REQUIRE(Engine.StepFrames(Frames) == Frames);
    }
};

}  // namespace

TEST_CASE("Without a set seed every play has its own, and Stop brings the next one", "[runtime][random_seed]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SampleEngine First(std::nullopt);
    const SampleEngine Second(std::nullopt);
    const u64 FirstPlay = First.GetSeed();
    CHECK(FirstPlay != Second.GetSeed());

    First.WalkForward(5);
    CHECK(First.GetSeed() == FirstPlay);
    CHECK(First.Engine.BuildCaptureMetadata()["random_seed"] == FirstPlay);
    REQUIRE(First.Engine.StopPlay());
    CHECK(First.GetSeed() != FirstPlay);
}

TEST_CASE("A set seed stays through Stop", "[runtime][random_seed]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SampleEngine Fixed(7u);
    Fixed.WalkForward(5);
    REQUIRE(Fixed.Engine.StopPlay());
    CHECK(Fixed.GetSeed() == 7u);
}

TEST_CASE("A play recorded with a drawn seed replays the same in an engine with another", "[runtime][random_seed]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SampleEngine Player(std::nullopt);
    Player.WalkForward(60);
    const core::Json Recording = test::ValueOf(Player.Engine.BuildInputRecording());

    SampleEngine Other(runtime::DefaultRandomSeed);
    REQUIRE(Other.GetSeed() != Player.GetSeed());
    REQUIRE(Other.Engine.StartReplay(Recording, -1.0));
    CHECK(Other.GetSeed() == Player.GetSeed());
    REQUIRE(Other.Engine.StepFrames(61) == 61u);
    CHECK(Other.Engine.InspectReplay()["result"]["matches"] == true);
}

TEST_CASE("A Fast Restart goes on with the seed of the play", "[runtime][random_seed]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Directory("random_seed_fast_restart");
    const std::string Path = (Directory.Path / "fast_restart.json").string();
    SampleEngine Before(std::nullopt);
    Before.WalkForward(5);
    const u64 Seed = Before.GetSeed();
    REQUIRE(Before.Engine.WriteFastRestart(Path));
    REQUIRE(Before.Engine.RebuildWorld());
    CHECK(Before.GetSeed() == Seed);

    SampleEngine After(std::nullopt);
    REQUIRE(After.Engine.LoadFastRestart(Path));
    CHECK(After.GetSeed() == Seed);
}
