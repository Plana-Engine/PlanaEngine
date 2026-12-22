#pragma once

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
    f32 OccludedVolumeDb = -12.0f;
    f32 OccludedLowPassHz = 1000.0f;
};

struct SoundCueChoice {
    usize SoundIndex = 0;
    f32 VolumeDb = 0.0f;
};

[[nodiscard]] SoundCueChoice ChooseSoundCuePlay(const SoundCueDescription& Cue, u32 Draw);

struct SoundCueFormat {
    using Document = SoundCueDescription;
    static constexpr std::string_view Name = "Sound cue";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Cue, core::Json& Out);
};

using SoundCueLibrary = platform::JsonFileLibrary<SoundCueFormat>;

}  // namespace plana::audio
