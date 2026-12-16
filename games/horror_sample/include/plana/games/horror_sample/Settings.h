#pragma once

// Settings: the graphics settings screen (game://ui/settings.ui.json), opened from the title with the "menu" action
// (Escape). Its dropdown picks the player's graphics quality, which the engine keeps in the player settings file (settings.json)
// (world::GraphicsSettingsRequest); "Close" or the cancel key closes it. HorrorSettingsResource mirrors the engine's
// quality for the dropdown to show.

#include <optional>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/GraphicsSettings.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// What the settings screen shows, written each tick on the title by horror_sample.show_settings.
struct HorrorSettingsResource {
    static constexpr std::string_view ResourceName = "HorrorSettings";

    // The dropdown row of the player's graphics quality (GraphicsQualityRow).
    u32 GraphicsQuality = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The settings screen's dropdown lists the qualities from High down: row 0 = High, 1 = Medium, 2 = Low.
[[nodiscard]] u32 GraphicsQualityRow(world::GraphicsQuality Quality);
// The quality of a dropdown row (UiActionMessage::Input); nothing for a row the dropdown does not have.
[[nodiscard]] std::optional<world::GraphicsQuality> GraphicsQualityOfRow(f32 Row);

// Registers HorrorSettingsResource and the screen's UI actions, and, on the title, horror_sample.open_settings,
// horror_sample.settings_actions and horror_sample.show_settings.
void RegisterSettingsComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterSettingsSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
