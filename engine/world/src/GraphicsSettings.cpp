#include "plana/world/GraphicsSettings.h"

#include <array>
#include <string>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::world {

namespace {

constexpr std::array<core::SchemaUpgradeStep, 0> PlayerSettingsUpgradeSteps{};

}  // namespace

const core::TypeDescriptor& GraphicsSettingsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GraphicsSettingsResource>(
            "GraphicsSettings",
            "The player's graphics quality (save://settings.json); change it with GraphicsSettingsRequest"
        )
            .EnumField("Quality", &GraphicsSettingsResource::Quality)
            .Describe("Low and Medium cap the costly render tuning values; High keeps them")
            .ReadOnly()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GraphicsSettingsRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GraphicsSettingsRequest>(
            "GraphicsSettingsRequest",
            "Sets the player's graphics quality; the runtime keeps it in save://settings.json"
        )
            .EnumField("Quality", &GraphicsSettingsRequest::Quality)
            .Describe("Low, Medium or High")
            .Build();
    return Descriptor;
}

core::Json GraphicsSettingsToJson(const GraphicsSettingsResource& Settings) {
    return core::Json{{"quality", std::string(core::EnumName(Settings.Quality))}};
}

core::Result<GraphicsSettingsResource> GraphicsSettingsFromJson(const core::Json& Section) {
    GraphicsSettingsResource Settings{};
    core::JsonObjectReader Reader(Section, "graphics");
    Reader.Read("quality", Settings.Quality);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Settings;
}

std::span<const core::SchemaUpgradeStep> GetPlayerSettingsUpgradeSteps() noexcept {
    return PlayerSettingsUpgradeSteps;
}

i32 GetPlayerSettingsSchemaVersion() noexcept {
    return core::CurrentSchemaVersion(PlayerSettingsUpgradeSteps);
}

core::Json PlayerSettingsToJson(const PlayerSettings& Settings) {
    return core::Json{
        {"schema_version", GetPlayerSettingsSchemaVersion()},
        {"graphics", GraphicsSettingsToJson(Settings.Graphics)},
    };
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
    core::JsonObjectReader Reader(Root, "settings");
    Reader.Read("schema_version", Version);
    if (!Reader.Has("graphics")) {
        Reader.Fail("graphics", "is required");
    } else {
        Reader.ReadRaw("graphics", GraphicsSection);
    }
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    core::Result<GraphicsSettingsResource> Graphics = GraphicsSettingsFromJson(GraphicsSection);
    if (!Graphics) {
        return core::Fail(std::move(Graphics).error().WithContext("settings"));
    }
    Settings.Graphics = *std::move(Graphics);
    return Settings;
}

core::Result<PlayerSettings> PlayerSettingsFromJson(core::Json Root) {
    return PlayerSettingsFromJson(std::move(Root), GetPlayerSettingsUpgradeSteps());
}

}  // namespace plana::world
