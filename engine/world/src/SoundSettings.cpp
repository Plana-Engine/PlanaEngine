#include "plana/world/SoundSettings.h"

#include <array>
#include <string_view>
#include <utility>

#include "plana/core/JsonObjectReader.h"

namespace plana::world {

namespace {

struct VolumeKey {
    std::string_view Name;
    f32 SoundSettingsResource::* Volume;
};

constexpr std::array VolumeKeys{
    VolumeKey{.Name = "master_volume", .Volume = &SoundSettingsResource::MasterVolume},
    VolumeKey{.Name = "music_volume", .Volume = &SoundSettingsResource::MusicVolume},
    VolumeKey{.Name = "effects_volume", .Volume = &SoundSettingsResource::EffectsVolume},
    VolumeKey{.Name = "ambience_volume", .Volume = &SoundSettingsResource::AmbienceVolume},
    VolumeKey{.Name = "ui_volume", .Volume = &SoundSettingsResource::UiVolume},
};

}  // namespace

const core::TypeDescriptor& SoundSettingsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SoundSettingsResource>(
            "The player's sound settings, volumes 0 silent to 1 as authored (save://settings.json); change them with "
            "SoundSettingsRequest"
        )
            .Field("MasterVolume", &SoundSettingsResource::MasterVolume)
            .Describe("Everything")
            .Range(0.0, 1.0)
            .ReadOnlyNotSaved()
            .Field("MusicVolume", &SoundSettingsResource::MusicVolume)
            .Describe("Music")
            .Range(0.0, 1.0)
            .ReadOnlyNotSaved()
            .Field("EffectsVolume", &SoundSettingsResource::EffectsVolume)
            .Describe("Sound effects")
            .Range(0.0, 1.0)
            .ReadOnlyNotSaved()
            .Field("AmbienceVolume", &SoundSettingsResource::AmbienceVolume)
            .Describe("Sounds of places")
            .Range(0.0, 1.0)
            .ReadOnlyNotSaved()
            .Field("UiVolume", &SoundSettingsResource::UiVolume)
            .Describe("Menu sounds")
            .Range(0.0, 1.0)
            .ReadOnlyNotSaved()
            .Field("Headphones", &SoundSettingsResource::Headphones)
            .Describe("Places sounds all around the head, for headphones; off, between the left and right speaker")
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SoundSettingsRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SoundSettingsRequest>(
            "Sets the player's sound settings it names, volumes 0 silent to 1 as authored, and keeps the others; the "
            "runtime keeps them in save://settings.json"
        )
            .Field("MasterVolume", &SoundSettingsRequest::MasterVolume)
            .Describe("Everything")
            .Range(0.0, 1.0)
            .Field("MusicVolume", &SoundSettingsRequest::MusicVolume)
            .Describe("Music")
            .Range(0.0, 1.0)
            .Field("EffectsVolume", &SoundSettingsRequest::EffectsVolume)
            .Describe("Sound effects")
            .Range(0.0, 1.0)
            .Field("AmbienceVolume", &SoundSettingsRequest::AmbienceVolume)
            .Describe("Sounds of places")
            .Range(0.0, 1.0)
            .Field("UiVolume", &SoundSettingsRequest::UiVolume)
            .Describe("Menu sounds")
            .Range(0.0, 1.0)
            .Field("Headphones", &SoundSettingsRequest::Headphones)
            .Describe("Places sounds all around the head, for headphones; off, between the left and right speaker")
            .Build();
    return Descriptor;
}

core::Json SoundSettingsToJson(const SoundSettingsResource& Settings) {
    const SoundSettingsResource Defaults{};
    core::Json Section = core::Json::MakeObject();
    for (const VolumeKey& Key : VolumeKeys) {
        if (Settings.*Key.Volume != Defaults.*Key.Volume) {
            Section[Key.Name] = Settings.*Key.Volume;
        }
    }
    if (Settings.Headphones != Defaults.Headphones) {
        Section["headphones"] = Settings.Headphones;
    }
    return Section;
}

core::Result<SoundSettingsResource> SoundSettingsFromJson(const core::Json& Section) {
    SoundSettingsResource Settings{};
    core::JsonObjectReader Reader(Section, "sound");
    for (const VolumeKey& Key : VolumeKeys) {
        f32& Volume = Settings.*Key.Volume;
        Reader.Read(Key.Name, Volume);
        if (!(Volume >= 0.0f && Volume <= 1.0f)) {
            Reader.Fail(Key.Name, "expected a number from 0 to 1");
        }
    }
    Reader.Read("headphones", Settings.Headphones);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Settings;
}

}  // namespace plana::world
