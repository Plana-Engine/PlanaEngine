#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestValueOf.h"
#include "plana/audio/SoundCue.h"
#include "plana/core/Json.h"

using namespace plana;

namespace {

[[nodiscard]] core::Result<audio::SoundCueDescription> ParseCue(const char* Text) {
    const core::Json Root = test::ValueOf(core::Json::Parse(Text));
    return audio::SoundCueFormat::Parse(Root, "game://audio/test.soundcue.json");
}

}  // namespace

TEST_CASE("A sound cue reads its sounds, loudness and distances, with defaults for what it leaves out", "[audio]") {
    const core::Result<audio::SoundCueDescription> Full = ParseCue(
        R"({"SchemaVersion": 1, "Sounds": ["game://audio/a.wav", "game://audio/b.wav"], "VolumeDb": -3,
            "VolumeVariationDb": 2, "MinDistanceM": 0.5, "MaxDistanceM": 12, "OccludedVolumeDb": -20,
            "OccludedLowPassHz": 600, "Category": "Ambience", "Priority": "High", "MaxVoices": 3})"
    );
    REQUIRE(Full);
    CHECK(Full->Sounds.size() == 2u);
    CHECK(Full->Sounds[1].GetPath() == "game://audio/b.wav");
    CHECK(Full->VolumeDb == -3.0f);
    CHECK(Full->VolumeVariationDb == 2.0f);
    CHECK(Full->Attenuation.MinDistanceM == 0.5f);
    CHECK(Full->Attenuation.MaxDistanceM == 12.0f);
    CHECK(Full->OccludedVolumeDb == -20.0f);
    CHECK(Full->OccludedLowPassHz == 600.0f);
    CHECK(Full->Category == audio::SoundCategory::Ambience);
    CHECK(Full->Priority == audio::SoundPriority::High);
    CHECK(Full->MaxVoices == 3u);

    const core::Result<audio::SoundCueDescription> Plain =
        ParseCue(R"({"SchemaVersion": 1, "Sounds": ["engine://audio/blip.wav"]})");
    REQUIRE(Plain);
    CHECK(Plain->VolumeDb == 0.0f);
    CHECK(Plain->VolumeVariationDb == 0.0f);
    CHECK(Plain->Attenuation.MinDistanceM == 1.0f);
    CHECK(Plain->Attenuation.MaxDistanceM == 30.0f);
    CHECK(Plain->OccludedVolumeDb == -12.0f);
    CHECK(Plain->OccludedLowPassHz == 1000.0f);
    CHECK(Plain->Category == audio::SoundCategory::Effects);
    CHECK(Plain->Priority == audio::SoundPriority::Normal);
    CHECK(Plain->MaxVoices == 8u);
}

TEST_CASE("A sound cue refuses a file it could not play as written", "[audio]") {
    CHECK_FALSE(ParseCue(R"({"Sounds": ["game://audio/a.wav"]})"));
    CHECK_FALSE(ParseCue(R"({"SchemaVersion": 1, "Sounds": []})"));
    CHECK_FALSE(ParseCue(R"({"SchemaVersion": 1, "Sounds": ["audio/a.wav"]})"));
    CHECK_FALSE(ParseCue(R"({"SchemaVersion": 1, "Sounds": ["game://audio/a.wav"], "Volume": 1})"));
    CHECK_FALSE(ParseCue(R"({"SchemaVersion": 1, "Sounds": ["game://audio/a.wav"], "MaxVoices": 0})"));
    CHECK_FALSE(ParseCue(R"({"SchemaVersion": 1, "Sounds": ["game://audio/a.wav"], "Category": "Noise"})"));
    CHECK_FALSE(ParseCue(R"({"SchemaVersion": 1, "Sounds": ["game://audio/a.wav"], "VolumeVariationDb": -1})"));
    CHECK_FALSE(ParseCue(R"({"SchemaVersion": 1, "Sounds": ["game://audio/a.wav"], "OccludedLowPassHz": 5})"));
    CHECK_FALSE(
        ParseCue(R"({"SchemaVersion": 1, "Sounds": ["game://audio/a.wav"], "MinDistanceM": 5, "MaxDistanceM": 5})")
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
    CHECK(audio::ChooseSoundCuePlay(Cue, 0x0000'0004u).SoundIndex == 1u);
    CHECK(audio::ChooseSoundCuePlay(Cue, 0x0000'0004u).VolumeDb == -2.0f);
    CHECK(audio::ChooseSoundCuePlay(Cue, 0xFFFF'0002u).SoundIndex == 2u);
    CHECK(audio::ChooseSoundCuePlay(Cue, 0xFFFF'0002u).VolumeDb == Catch::Approx(-6.0f));
    CHECK(audio::ChooseSoundCuePlay(Cue, 0x8000'0000u).VolumeDb == Catch::Approx(-4.0f).margin(1.0e-3));
}
