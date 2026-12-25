#pragma once

#include <optional>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

// Volumes are slider positions: 0 is silent, 1 is as authored.
struct SoundSettingsResource {
    static constexpr std::string_view ResourceName = "SoundSettings";
    using WriteKey = runtime::RuntimeWriteKey;

    f32 MasterVolume = 1.0f;
    f32 MusicVolume = 1.0f;
    f32 EffectsVolume = 1.0f;
    f32 AmbienceVolume = 1.0f;
    f32 UiVolume = 1.0f;
    // The player listens with headphones: placed sounds are heard from in front, behind, above and below too.
    bool Headphones = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    friend bool operator==(const SoundSettingsResource&, const SoundSettingsResource&) = default;
};

struct SoundSettingsRequest {
    std::optional<f32> MasterVolume;
    std::optional<f32> MusicVolume;
    std::optional<f32> EffectsVolume;
    std::optional<f32> AmbienceVolume;
    std::optional<f32> UiVolume;
    std::optional<bool> Headphones;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] core::Json SoundSettingsToJson(const SoundSettingsResource& Settings);
[[nodiscard]] core::Result<SoundSettingsResource> SoundSettingsFromJson(const core::Json& Section);

}  // namespace plana::world
