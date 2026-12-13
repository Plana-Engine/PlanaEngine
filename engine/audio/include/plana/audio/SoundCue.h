#pragma once

// A sound cue (`.soundcue.json`): what one world::SoundPlayRequest plays. It names one or more sound files, of which
// each play takes one at random so repeated sounds (footsteps, doors) do not all sound the same, with its loudness and
// how far it carries:
//
//   {
//     "schema_version": 1,
//     "sounds": ["game://audio/footstep_1.wav", "game://audio/footstep_2.wav"],
//     "volume_db": -3.0,             // optional, 0 = as recorded
//     "volume_variation_db": 2.0,    // optional: each play is up to this much quieter, at random
//     "min_distance_m": 1.0,         // optional: full volume up to here
//     "max_distance_m": 30.0         // optional: silent from here
//   }

#include <string_view>
#include <vector>

#include "plana/audio/SpatialMix.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/JsonFileLibrary.h"

namespace plana::audio {

inline constexpr i32 SoundCueSchemaVersion = 1;

struct SoundCueDescription {
    std::vector<core::SoundPath> Sounds;
    f32 VolumeDb = 0.0f;
    f32 VolumeVariationDb = 0.0f;
    SpatialAttenuation Attenuation{};
};

// One play of a cue: which of its sounds and how loud.
struct SoundCueChoice {
    usize SoundIndex = 0;
    f32 VolumeDb = 0.0f;
};

// The play that the random draw Draw (any u32, uniformly spread) makes of Cue (at least one sound).
[[nodiscard]] SoundCueChoice ChooseSoundCuePlay(const SoundCueDescription& Cue, u32 Draw);

struct SoundCueFormat {
    using Document = SoundCueDescription;
    static constexpr std::string_view Name = "Sound cue";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Cue, core::Json& Out);
};

// Loaded cue files by logical path (`game://audio/door_open.soundcue.json`).
using SoundCueLibrary = platform::JsonFileLibrary<SoundCueFormat>;

}  // namespace plana::audio
