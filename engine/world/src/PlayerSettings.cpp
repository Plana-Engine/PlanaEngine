#include "plana/world/PlayerSettings.h"

#include <array>
#include <utility>

#include "plana/core/JsonObjectReader.h"

namespace plana::world {

namespace {

constexpr std::array<core::SchemaUpgradeStep, 0> PlayerSettingsUpgradeSteps{};

}  // namespace

std::span<const core::SchemaUpgradeStep> GetPlayerSettingsUpgradeSteps() noexcept {
    return PlayerSettingsUpgradeSteps;
}

i32 GetPlayerSettingsSchemaVersion() noexcept {
    return core::CurrentSchemaVersion(PlayerSettingsUpgradeSteps);
}

core::Json PlayerSettingsToJson(const PlayerSettings& Settings) {
    core::Json Root{
        {"schema_version", GetPlayerSettingsSchemaVersion()},
        {"graphics", GraphicsSettingsToJson(Settings.Graphics)},
    };
    if (core::Json Sound = SoundSettingsToJson(Settings.Sound); !Sound.IsEmpty()) {
        Root["sound"] = std::move(Sound);
    }
    return Root;
}

core::Result<PlayerSettings> PlayerSettingsFromJson(
    core::Json Root,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
) {
    if (core::Result<void> Upgraded = core::UpgradeSchemaVersion(Root, UpgradeSteps); !Upgraded) {
        return core::Fail(std::move(Upgraded).error().WithContext("settings"));
    }
    PlayerSettings Settings{};
    i32 Version = 0;
    core::Json GraphicsSection;
    core::Json SoundSection = core::Json::MakeObject();
    core::JsonObjectReader Reader(Root, "settings");
    Reader.Read("schema_version", Version);
    Reader.ReadRequired("graphics", GraphicsSection);
    Reader.Read("sound", SoundSection);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    core::Result<GraphicsSettingsResource> Graphics = GraphicsSettingsFromJson(GraphicsSection);
    if (!Graphics) {
        return core::Fail(std::move(Graphics).error().WithContext("settings"));
    }
    core::Result<SoundSettingsResource> Sound = SoundSettingsFromJson(SoundSection);
    if (!Sound) {
        return core::Fail(std::move(Sound).error().WithContext("settings"));
    }
    Settings.Graphics = *std::move(Graphics);
    Settings.Sound = *std::move(Sound);
    return Settings;
}

core::Result<PlayerSettings> PlayerSettingsFromJson(core::Json Root) {
    return PlayerSettingsFromJson(std::move(Root), GetPlayerSettingsUpgradeSteps());
}

}  // namespace plana::world
