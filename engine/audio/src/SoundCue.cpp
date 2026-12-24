#include "plana/audio/SoundCue.h"

#include <algorithm>
#include <format>
#include <limits>
#include <string>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::audio {

namespace {

constexpr f32 MinLowPassHz = 20.0f;

void ReadAtLeast(core::JsonObjectReader& Reader, std::string_view Key, f32 Minimum, f32& InOutValue) {
    Reader.Read(Key, InOutValue);
    if (InOutValue < Minimum) {
        Reader.Fail(Key, std::format("expected a number of at least {}", Minimum));
    }
}

}  // namespace

SoundCueChoice ChooseSoundCuePlay(const SoundCueDescription& Cue, u32 Draw) {
    const u32 SoundCount = static_cast<u32>(std::max<usize>(Cue.Sounds.size(), 1u));
    const f32 VolumeFraction = static_cast<f32>(Draw >> 16u) / static_cast<f32>(std::numeric_limits<u16>::max());
    return SoundCueChoice{
        .SoundIndex = static_cast<usize>((Draw & 0xFFFFu) % SoundCount),
        .VolumeDb = Cue.VolumeDb - (VolumeFraction * Cue.VolumeVariationDb),
    };
}

core::Result<SoundCueDescription> SoundCueFormat::Parse(const core::Json& Root, std::string_view) {
    core::JsonObjectReader Reader(Root, "");
    i32 SchemaVersion = 0;
    Reader.ReadRequired("schema_version", SchemaVersion);
    if (SchemaVersion != SoundCueSchemaVersion) {
        Reader.Fail("schema_version", std::format("expected {}", SoundCueSchemaVersion));
    }
    SoundCueDescription Cue{};
    Reader.ReadRequired("sounds", Cue.Sounds);
    if (Cue.Sounds.empty()) {
        Reader.Fail("sounds", "expected a list of at least one sound file");
    }
    Reader.Read("category", Cue.Category);
    Reader.Read("priority", Cue.Priority);
    Reader.Read("max_voices", Cue.MaxVoices);
    if (Cue.MaxVoices == 0u) {
        Reader.Fail("max_voices", "expected at least 1");
    }
    Reader.Read("volume_db", Cue.VolumeDb);
    ReadAtLeast(Reader, "volume_variation_db", 0.0f, Cue.VolumeVariationDb);
    ReadAtLeast(Reader, "min_distance_m", MinAttenuationDistanceM, Cue.Attenuation.MinDistanceM);
    ReadAtLeast(Reader, "max_distance_m", MinAttenuationDistanceM, Cue.Attenuation.MaxDistanceM);
    if (Cue.Attenuation.MaxDistanceM <= Cue.Attenuation.MinDistanceM) {
        Reader.Fail("max_distance_m", "expected more than min_distance_m");
    }
    Reader.Read("occluded_volume_db", Cue.OccludedVolumeDb);
    ReadAtLeast(Reader, "occluded_low_pass_hz", MinLowPassHz, Cue.OccludedLowPassHz);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Cue;
}

void SoundCueFormat::Inspect(const Document& Cue, core::Json& Out) {
    core::Json Sounds = core::Json::MakeArray();
    for (const core::SoundPath& Sound : Cue.Sounds) {
        Sounds.PushBack(Sound.GetPath());
    }
    Out["sounds"] = std::move(Sounds);
    Out["category"] = core::EnumName(Cue.Category);
    Out["priority"] = core::EnumName(Cue.Priority);
    Out["max_voices"] = Cue.MaxVoices;
}

}  // namespace plana::audio
