#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/PlayerSettings.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

[[nodiscard]] core::Json ReadJsonFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
    return core::Json::Parse(Text).value_or(core::Json());
}

[[nodiscard]] world::SoundSettingsResource VolumesOf(const runtime::Runtime& Engine) {
    const auto* Settings = Engine.GetWorld().TryGetResource<world::SoundSettingsResource>();
    REQUIRE(Settings != nullptr);
    return *Settings;
}

}  // namespace

TEST_CASE("The sound section keeps only changed volumes and refuses one outside 0 to 1", "[world]") {
    CHECK(world::SoundSettingsToJson({}).IsEmpty());
    const world::SoundSettingsResource Quieter{.MusicVolume = 0.25f};
    const core::Json Written = world::SoundSettingsToJson(Quieter);
    CHECK(Written == core::Json{{"music_volume", 0.25f}});
    const core::Result<world::SoundSettingsResource> Read = world::SoundSettingsFromJson(Written);
    REQUIRE(Read);
    CHECK(*Read == Quieter);

    const world::SoundSettingsResource Headphones{.Headphones = true};
    CHECK(world::SoundSettingsToJson(Headphones) == core::Json{{"headphones", true}});
    const core::Result<world::SoundSettingsResource> ReadHeadphones =
        world::SoundSettingsFromJson(core::Json{{"headphones", true}});
    REQUIRE(ReadHeadphones);
    CHECK(*ReadHeadphones == Headphones);

    CHECK_FALSE(world::SoundSettingsFromJson(core::Json{{"music_volume", 1.5f}}));
    CHECK_FALSE(world::SoundSettingsFromJson(core::Json{{"music_volume", -0.1f}}));
    CHECK_FALSE(world::SoundSettingsFromJson(core::Json{{"noise_volume", 0.5f}}));
}

TEST_CASE(
    "SoundSettingsRequest changes the volumes it names, heard at once and kept for the next run",
    "[runtime][audio]"
) {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Saves("plana_sound_settings");
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-sound-settings-test");
    Config.SaveDirectory = Saves.Path.string();
    {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        world::World& World = Engine.GetWorld();
        World.SendRequest(
            world::SoundPlayRequest{.Cue = core::SoundCuePath("engine://audio/hum.soundcue.json"), .Spatial = false}
        );
        REQUIRE(Engine.StepFrames(1) == 1u);
        World.SendRequest(world::SoundSettingsRequest{.EffectsVolume = 0.5f});
        REQUIRE(Engine.SendRecordedRequest("SoundSettingsRequest", {{"music_volume", 0.75f}}));
        CHECK_FALSE(Engine.SendRecordedRequest("SoundSettingsRequest", {{"music_volume", 2.0f}}));
        REQUIRE(Engine.StepFrames(2) == 2u);
        CHECK(VolumesOf(Engine) == world::SoundSettingsResource{.MusicVolume = 0.75f, .EffectsVolume = 0.5f});
        const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE(Streams.Size() == 1u);
        CHECK(test::ValueOf(Streams[usize{0}]["gain"].AsF32()) == Catch::Approx(0.25f));
        CHECK(
            ReadJsonFile(Saves.Path / "settings.json")["sound"] ==
            core::Json{{"music_volume", 0.75f}, {"effects_volume", 0.5f}}
        );
        CHECK(Engine.GetAudioEngine().Inspect()["headphones"] == false);
        World.SendRequest(world::SoundSettingsRequest{.Headphones = true});
        REQUIRE(Engine.StepFrames(2) == 2u);
        CHECK(Engine.GetAudioEngine().Inspect()["headphones"] == true);
        World.SendRequest(world::SoundSettingsRequest{.Headphones = false});
        REQUIRE(Engine.StepFrames(1) == 1u);
        Engine.ClearWorldScene("next");
        REQUIRE(Engine.StepFrames(1) == 1u);
        CHECK(VolumesOf(Engine).EffectsVolume == 0.5f);
    }
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    CHECK(VolumesOf(Engine) == world::SoundSettingsResource{.MusicVolume = 0.75f, .EffectsVolume = 0.5f});
}
