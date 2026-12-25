#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* Hum = "engine://audio/hum.soundcue.json";

// A game folder with cues that all play the one-second engine hum, and a camera at the origin that hears them.
struct Stage {
    test::ScopedConsoleSilence Quiet;
    test::ScopedTemporaryDirectory Game{"plana_sound_limits"};
    runtime::Runtime Engine;

    explicit Stage(std::string_view LoudCueFields = {}) {
        WriteCue("one_voice", R"("max_voices": 1)");
        WriteCue("many", R"("max_voices": 1000)");
        WriteCue("urgent", R"("priority": "High", "volume_db": -30)");
        WriteCue("loud", LoudCueFields);
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-sound-limits-test");
        Config.GameContentRootDirectory = Game.Path.string();
        REQUIRE(Engine.Initialize(Config));
        world::World& World = Engine.GetWorld();
        const world::EntityId Camera = World.Spawn("Camera");
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<world::ProjectionComponent>(Camera);
        Step();
    }

    void WriteCue(std::string_view Name, std::string_view Fields) const {
        std::ofstream(Game.Path / std::format("{}.soundcue.json", Name)) << std::format(
            R"({{"schema_version": 1, "sounds": ["engine://audio/hum.wav"]{}{}}})",
            Fields.empty() ? "" : ", ",
            Fields
        );
    }

    [[nodiscard]] world::EntityRef SpawnAt(f64 DistanceM) {
        world::World& World = Engine.GetWorld();
        const world::EntityId Emitter = World.Spawn("Emitter");
        World.AddOrReplace<world::TransformComponent>(
            Emitter,
            world::TransformComponent{.Position = {0.0, 0.0, -DistanceM}}
        );
        return World.MakeRef(Emitter);
    }

    void Play(const char* Cue, const world::EntityRef& Emitter) {
        Engine.GetWorld().SendRequest(
            world::SoundPlayRequest{.Cue = core::SoundCuePath(core::PathText{Cue}), .Emitter = Emitter}
        );
    }

    void PlayFlat(const char* Cue, f32 VolumeDb = 0.0f) {
        Engine.GetWorld().SendRequest(
            world::SoundPlayRequest{
                .Cue = core::SoundCuePath(core::PathText{Cue}),
                .Spatial = false,
                .VolumeDb = VolumeDb
            }
        );
    }

    void Step(u32 Frames = 1) {
        REQUIRE(Engine.StepFrames(Frames) == Frames);
    }

    [[nodiscard]] core::Json Streams() {
        return Engine.GetAudioEngine().Inspect()["streams"];
    }

    [[nodiscard]] core::Json Voices() {
        return Engine.Inspect()["audio"]["sound_voices"];
    }
};

}  // namespace

TEST_CASE(
    "Hundreds of the same sound at once play only as many as the cue allows, the nearest first",
    "[runtime][audio]"
) {
    Stage S;
    for (u32 Index = 0; Index < 300u; ++Index) {
        S.Play(Hum, S.SpawnAt(25.0 - (0.08 * Index)));
    }
    S.Step();
    const core::Json Streams = S.Streams();
    REQUIRE(Streams.Size() == 8u);
    for (usize Index = 0; Index < Streams.Size(); ++Index) {
        CHECK(test::ValueOf(Streams[Index]["gain"].AsF32()) > 0.5f);
    }
    CHECK(S.Voices()["playing"] == 8u);
    CHECK(S.Voices()["requests_over_limit"] == 292u);
}

TEST_CASE("Playing sounds give way to a clearly louder one, not to an equal one", "[runtime][audio]") {
    Stage S;
    constexpr const char* OneVoice = "game://one_voice.soundcue.json";
    S.Play(OneVoice, S.SpawnAt(5.0));
    S.Step();
    const core::Json First = S.Streams()[usize{0}]["handle"];
    S.Play(OneVoice, S.SpawnAt(5.0));
    S.Step();
    REQUIRE(S.Streams().Size() == 1u);
    CHECK(S.Streams()[usize{0}]["handle"] == First);
    S.Play(OneVoice, S.SpawnAt(2.0));
    S.Step();
    REQUIRE(S.Streams().Size() == 1u);
    CHECK(S.Streams()[usize{0}]["handle"] != First);
}

TEST_CASE(
    "All cues together stay below the total, where a High cue takes the place of a louder one",
    "[runtime][audio]"
) {
    Stage S;
    const u32 Max = test::ValueOf(S.Voices()["max"].AsU32());
    for (u32 Index = 0; Index < Max + 20u; ++Index) {
        S.PlayFlat("game://many.soundcue.json");
    }
    S.Step();
    CHECK(S.Streams().Size() == Max);
    S.PlayFlat(Hum);
    S.PlayFlat("game://urgent.soundcue.json");
    S.Step();
    REQUIRE(S.Streams().Size() == Max);
    CHECK(test::ValueOf(S.Streams()[usize{Max - 1u}]["gain"].AsF32()) == Catch::Approx(0.0316228f));
}

TEST_CASE("A sound too far away to be heard does not start", "[runtime][audio]") {
    Stage S;
    S.Play(Hum, S.SpawnAt(31.0));
    S.Step();
    CHECK(S.Streams().IsEmpty());
    CHECK(S.Voices()["requests_over_limit"] == 0u);
}

TEST_CASE("A place's looping sound that lost its voice comes back when there is room", "[runtime][audio]") {
    Stage S;
    world::World& World = S.Engine.GetWorld();
    constexpr const char* OneVoice = "game://one_voice.soundcue.json";
    const world::EntityRef Fridge = S.SpawnAt(10.0);
    World.AddOrReplace<world::AmbientSoundComponent>(World.Resolve(Fridge)).Cue = core::SoundCuePath(OneVoice);
    S.Step(2);
    REQUIRE(S.Streams().Size() == 1u);
    REQUIRE(S.Streams()[usize{0}]["looping"] == true);
    S.Play(OneVoice, S.SpawnAt(2.0));
    S.Step();
    REQUIRE(S.Streams().Size() == 1u);
    CHECK(S.Streams()[usize{0}]["looping"] == false);
    S.Step(65);
    REQUIRE(S.Streams().Size() == 1u);
    CHECK(S.Streams()[usize{0}]["looping"] == true);
}

TEST_CASE("A request's volume is added to its cue's", "[runtime][audio]") {
    Stage S(R"("volume_db": 6)");
    S.PlayFlat("game://loud.soundcue.json", -26.0f);
    S.Step();
    REQUIRE(S.Streams().Size() == 1u);
    CHECK(test::ValueOf(S.Streams()[usize{0}]["gain"].AsF32()) == Catch::Approx(0.1f));
}
