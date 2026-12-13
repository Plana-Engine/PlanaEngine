#include "plana/audio/SoundCue.h"

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace plana::audio {

namespace {

constexpr std::array<std::string_view, 8> CueKeys = {
    "schema_version",
    "sounds",
    "volume_db",
    "volume_variation_db",
    "min_distance_m",
    "max_distance_m",
    "occluded_volume_db",
    "occluded_low_pass_hz"
};
// Below this a low-pass filter takes out nearly everything.
constexpr f32 MinLowPassHz = 20.0f;

core::Result<f32> ReadNumber(const core::Json& Root, std::string_view Key, f32 Default, f32 Minimum) {
    const core::Json* Value = Root.Find(Key);
    if (Value == nullptr) {
        return Default;
    }
    const std::optional<f32> Number = Value->AsF32();
    if (!Number.has_value() || *Number < Minimum) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{}: expected a number of at least {}", Key, Minimum)
        );
    }
    return *Number;
}

}  // namespace

SoundCueChoice ChooseSoundCuePlay(const SoundCueDescription& Cue, u32 Draw) {
    // The low half picks the sound, the high half the volume, so the two do not move together.
    const u32 SoundCount = static_cast<u32>(std::max<usize>(Cue.Sounds.size(), 1u));
    const f32 VolumeFraction = static_cast<f32>(Draw >> 16u) / static_cast<f32>(std::numeric_limits<u16>::max());
    return SoundCueChoice{
        .SoundIndex = static_cast<usize>((Draw & 0xFFFFu) % SoundCount),
        .VolumeDb = Cue.VolumeDb - (VolumeFraction * Cue.VolumeVariationDb),
    };
}

core::Result<SoundCueDescription> SoundCueFormat::Parse(const core::Json& Root, std::string_view /*Path*/) {
    if (!Root.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "(root): expected an object");
    }
    for (const auto& [Key, Value] : Root.Members()) {
        if (std::ranges::find(CueKeys, Key) == CueKeys.end()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: not a sound cue key", Key));
        }
    }
    if (Root["schema_version"].AsI32() != SoundCueSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("schema_version: expected {}", SoundCueSchemaVersion)
        );
    }
    const core::Json& Sounds = Root["sounds"];
    if (!Sounds.IsArray() || Sounds.IsEmpty()) {
        return core::Fail(core::ErrorCode::InvalidData, "sounds: expected a list of at least one sound file");
    }
    SoundCueDescription Cue{};
    for (const core::Json& Sound : Sounds.Elements()) {
        const std::string* Text = Sound.AsString();
        if (Text == nullptr) {
            return core::Fail(core::ErrorCode::InvalidData, "sounds: expected sound file paths");
        }
        if (std::string Problem = core::CheckAssetPathForm(core::AssetPathKind::Sound, *Text); !Problem.empty()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("sounds: {}", Problem));
        }
        Cue.Sounds.emplace_back(*Text);
    }
    const core::Result<f32> VolumeDb = ReadNumber(Root, "volume_db", 0.0f, std::numeric_limits<f32>::lowest());
    const core::Result<f32> VariationDb = ReadNumber(Root, "volume_variation_db", 0.0f, 0.0f);
    const core::Result<f32> MinDistanceM = ReadNumber(Root, "min_distance_m", 1.0f, MinAttenuationDistanceM);
    const core::Result<f32> MaxDistanceM = ReadNumber(Root, "max_distance_m", 30.0f, MinAttenuationDistanceM);
    const core::Result<f32> OccludedDb =
        ReadNumber(Root, "occluded_volume_db", -12.0f, std::numeric_limits<f32>::lowest());
    const core::Result<f32> OccludedHz = ReadNumber(Root, "occluded_low_pass_hz", 1000.0f, MinLowPassHz);
    for (const core::Result<f32>* Read :
         {&VolumeDb, &VariationDb, &MinDistanceM, &MaxDistanceM, &OccludedDb, &OccludedHz}) {
        if (!*Read) {
            return core::Fail(Read->error());
        }
    }
    if (*MaxDistanceM <= *MinDistanceM) {
        return core::Fail(core::ErrorCode::InvalidData, "max_distance_m: expected more than min_distance_m");
    }
    Cue.VolumeDb = *VolumeDb;
    Cue.VolumeVariationDb = *VariationDb;
    Cue.Attenuation = {.MinDistanceM = *MinDistanceM, .MaxDistanceM = *MaxDistanceM};
    Cue.OccludedVolumeDb = *OccludedDb;
    Cue.OccludedLowPassHz = *OccludedHz;
    return Cue;
}

void SoundCueFormat::Inspect(const Document& Cue, core::Json& Out) {
    core::Json Sounds = core::Json::MakeArray();
    for (const core::SoundPath& Sound : Cue.Sounds) {
        Sounds.PushBack(Sound.GetPath());
    }
    Out["sounds"] = std::move(Sounds);
}

}  // namespace plana::audio
