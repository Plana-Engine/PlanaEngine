#include "plana/games/horror_sample/Settings.h"

#include <array>
#include <cmath>
#include <optional>

#include "plana/core/AssetPath.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/games/horror_sample/Flow.h"

namespace plana::games::horror_sample {

namespace {

constexpr std::array<world::GraphicsQuality, 3> RowQualities{
    world::GraphicsQuality::High,
    world::GraphicsQuality::Medium,
    world::GraphicsQuality::Low,
};

constexpr core::StringId MenuAction = "menu"_id;
constexpr core::StringId QualityAction = "horror.graphics_quality"_id;
constexpr core::StringId CloseAction = "horror.close_settings"_id;
constexpr std::string_view SettingsScreen = "game://ui/settings.ui.json";

using OpenSettingsWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerComponent, gameplay::PlayerInputs>,
    world::Writes<>,
    world::Sends<gameplay::OpenScreenRequest>>;
using SettingsActionsWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage>,
    world::Writes<>,
    world::Sends<world::GraphicsSettingsRequest, gameplay::CloseScreenRequest>>;
using ShowSettingsWorld =
    gameplay::GameWorld<world::Reads<world::GraphicsSettingsResource>, world::Writes<HorrorSettingsResource>>;

void OpenSettings(OpenSettingsWorld& WorldRef) {
    const gameplay::PlayerInputs& Inputs = WorldRef.GetResource<gameplay::PlayerInputs>();
    bool Pressed = false;
    WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
        Pressed = Pressed || Inputs.ForPlayer(Player).WasActionPressed(MenuAction);
    });
    if (Pressed) {
        WorldRef.SendRequest(gameplay::OpenScreenRequest{.Path = core::UiScreenPath(SettingsScreen)});
    }
}

void HandleSettingsActions(SettingsActionsWorld& WorldRef) {
    for (const gameplay::UiActionMessage& Message : WorldRef.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == QualityAction) {
            if (const std::optional<world::GraphicsQuality> Quality = GraphicsQualityOfRow(Message.Input)) {
                WorldRef.SendRequest(world::GraphicsSettingsRequest{.Quality = *Quality});
            }
        } else if (Message.Action == CloseAction) {
            WorldRef.SendRequest(gameplay::CloseScreenRequest{.Path = core::UiScreenPath(SettingsScreen)});
        }
    }
}

void ShowSettings(ShowSettingsWorld& WorldRef) {
    WorldRef.GetResource<HorrorSettingsResource>().GraphicsQuality =
        GraphicsQualityRow(WorldRef.GetResource<world::GraphicsSettingsResource>().Quality);
}

}  // namespace

const core::TypeDescriptor& HorrorSettingsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HorrorSettingsResource>(
            "HorrorSettings",
            "Horror sample settings screen: the values its bindings show (game://ui/settings.ui.json)"
        )
            .Field("GraphicsQuality", &HorrorSettingsResource::GraphicsQuality)
            .Describe("Dropdown row of the player's graphics quality: 0 High, 1 Medium, 2 Low")
            .ReadOnly()
            .Build();
    return Descriptor;
}

u32 GraphicsQualityRow(world::GraphicsQuality Quality) {
    switch (Quality) {
        case world::GraphicsQuality::High:
            return 0u;
        case world::GraphicsQuality::Medium:
            return 1u;
        case world::GraphicsQuality::Low:
            return 2u;
    }
    return 0u;
}

std::optional<world::GraphicsQuality> GraphicsQualityOfRow(f32 Row) {
    if (!(Row >= 0.0f) || Row != std::floor(Row) || Row >= static_cast<f32>(RowQualities.size())) {
        return std::nullopt;
    }
    return RowQualities[static_cast<usize>(Row)];
}

void RegisterSettingsComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameResource<HorrorSettingsResource>();
    Components.RegisterUiAction(QualityAction.GetText());
    Components.RegisterUiAction(CloseAction.GetText());
}

core::Result<void> RegisterSettingsSystems(gameplay::GameSystemRegistrar& Systems) {
    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Title,
            {.Name = "horror_sample.open_settings", .Stage = world::SystemStage::Input},
            OpenSettings
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Title,
            {.Name = "horror_sample.settings_actions", .Stage = world::SystemStage::PrePhysics},
            HandleSettingsActions
        );
        !Added) {
        return Added;
    }
    return Systems.AddInState(
        HorrorState::Title,
        {.Name = "horror_sample.show_settings", .Stage = world::SystemStage::PostPhysics},
        ShowSettings
    );
}

}  // namespace plana::games::horror_sample
