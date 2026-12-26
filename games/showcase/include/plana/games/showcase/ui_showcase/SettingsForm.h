#pragma once

// SettingsForm: a settings screen with every kind of control: sliders, checkboxes, choices, a dropdown and a text
// field. Each control shows the resource (UiBind) and asks for an action (UiAction); the game alone changes the
// resource. The graphics quality is the engine's own; the other values belong to this page and change nothing outside
// this screen.

#include <string>

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct SettingsFormResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    bool Started = false;
    f32 Music = 0.0f;
    f32 Effects = 0.0f;
    std::string MusicText;
    std::string EffectsText;
    bool Subtitles = false;
    bool InvertLook = false;
    u32 GraphicsQuality = 0;
    std::string PlayerName;
    bool Stamped = false;
    u32 StampPlays = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SettingsFormComponent {
    f32 Music = 0.0f;
    f32 Effects = 0.0f;
    bool Subtitles = false;
    bool InvertLook = false;
    core::StringId PlayerName;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterSettingsFormComponents(gameplay::GameComponentRegistrar& Components);
void RegisterSettingsFormSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
