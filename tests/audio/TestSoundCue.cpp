// Sound cue files (plana/audio/SoundCue.h): what they accept and refuse, and how a play picks its sound and volume.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <optional>

#include "plana/audio/SoundCue.h"
#include "plana/core/Json.h"

using namespace plana;

namespace {

[[nodiscard]] core::Result<audio::SoundCueDescription> ParseCue(const char* Text) {
    const std::optional<core::Json> Root = core::Json::Parse(Text);
    if (!Root.has_value()) {
        FAIL("not valid JSON: " << Text);
        return core::Fail(core::ErrorCode::InvalidData, "not valid JSON");
    }
    return audio::SoundCueFormat::Parse(*Root, "game://audio/test.soundcue.json");
}

}  // namespace

TEST_CASE("A sound cue reads its sounds, loudness and distances, with defaults for what it leaves out", "[audio]") {
    const core::Result<audio::SoundCueDescription> Full = ParseCue(
        R"({"schema_version": 1, "sounds": ["game://audio/a.wav", "game://audio/b.wav"], "volume_db": -3,
            "volume_variation_db": 2, "min_distance_m": 0.5, "max_distance_m": 12})"
    );
    REQUIRE(Full);
    CHECK(Full->Sounds.size() == 2u);
    CHECK(Full->Sounds[1].GetPath() == "game://audio/b.wav");
    CHECK(Full->VolumeDb == -3.0f);
    CHECK(Full->VolumeVariationDb == 2.0f);
    CHECK(Full->Attenuation.MinDistanceM == 0.5f);
    CHECK(Full->Attenuation.MaxDistanceM == 12.0f);

    const core::Result<audio::SoundCueDescription> Plain =
        ParseCue(R"({"schema_version": 1, "sounds": ["engine://audio/blip.wav"]})");
    REQUIRE(Plain);
    CHECK(Plain->VolumeDb == 0.0f);
    CHECK(Plain->VolumeVariationDb == 0.0f);
    CHECK(Plain->Attenuation.MinDistanceM == 1.0f);
    CHECK(Plain->Attenuation.MaxDistanceM == 30.0f);
}

TEST_CASE("A sound cue refuses a file it could not play as written", "[audio]") {
    CHECK_FALSE(ParseCue(R"({"sounds": ["game://audio/a.wav"]})"));
    CHECK_FALSE(ParseCue(R"({"schema_version": 1, "sounds": []})"));
    CHECK_FALSE(ParseCue(R"({"schema_version": 1, "sounds": ["audio/a.wav"]})"));
    CHECK_FALSE(ParseCue(R"({"schema_version": 1, "sounds": ["game://audio/a.wav"], "volume": 1})"));
    CHECK_FALSE(ParseCue(R"({"schema_version": 1, "sounds": ["game://audio/a.wav"], "volume_variation_db": -1})"));
    CHECK_FALSE(
        ParseCue(R"({"schema_version": 1, "sounds": ["game://audio/a.wav"], "min_distance_m": 5, "max_distance_m": 5})")
    );
}

TEST_CASE("A play of a sound cue picks one of its sounds and a volume within its variation", "[audio]") {
    audio::SoundCueDescription Cue{};
    Cue.Sounds = {
        core::SoundPath("game://audio/a.wav"),
        core::SoundPath("game://audio/b.wav"),
        core::SoundPath("game://audio/c.wav")
    };
    Cue.VolumeDb = -2.0f;
    Cue.VolumeVariationDb = 4.0f;
    // The low 16 bits pick the sound, the high 16 bits how much quieter it plays.
    CHECK(audio::ChooseSoundCuePlay(Cue, 0x0000'0004u).SoundIndex == 1u);
    CHECK(audio::ChooseSoundCuePlay(Cue, 0x0000'0004u).VolumeDb == -2.0f);
    CHECK(audio::ChooseSoundCuePlay(Cue, 0xFFFF'0002u).SoundIndex == 2u);
    CHECK(audio::ChooseSoundCuePlay(Cue, 0xFFFF'0002u).VolumeDb == Catch::Approx(-6.0f));
    CHECK(audio::ChooseSoundCuePlay(Cue, 0x8000'0000u).VolumeDb == Catch::Approx(-4.0f).margin(1.0e-3));
}
