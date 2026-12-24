#pragma once

#include <span>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/SchemaUpgrade.h"
#include "plana/core/Types.h"
#include "plana/world/GraphicsSettings.h"
#include "plana/world/SoundSettings.h"

namespace plana::world {

struct PlayerSettings {
    GraphicsSettingsResource Graphics{};
    SoundSettingsResource Sound{};

    friend bool operator==(const PlayerSettings&, const PlayerSettings&) = default;
};

[[nodiscard]] std::span<const core::SchemaUpgradeStep> GetPlayerSettingsUpgradeSteps() noexcept;
[[nodiscard]] i32 GetPlayerSettingsSchemaVersion() noexcept;
[[nodiscard]] core::Json PlayerSettingsToJson(const PlayerSettings& Settings);
[[nodiscard]] core::Result<PlayerSettings> PlayerSettingsFromJson(
    core::Json Root,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
);
[[nodiscard]] core::Result<PlayerSettings> PlayerSettingsFromJson(core::Json Root);

}  // namespace plana::world
