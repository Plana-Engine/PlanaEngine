#pragma once

// Hud: what the player sees on screen. Each game state has one screen, which the engine opens and closes with the
// state: the title, the HUD while playing, and the caught and escaped screens. The game never touches UI entities:
// horror_sample.update_hud writes HorrorHudResource each tick, and the screens' bindings (content/ui/*.ui.json) copy
// its fields. Every string players read is a string-table key (content/localization/ko.json).
//   prompt   the selected option's prompt (or disabled reason) from InteractorRuntimeComponent, over the object
//            (UiWorldAnchor)
//   memo     what a memo says (MemoTextKey), while the player keeps looking at a memo they read
//   keys     the keys the player carries (KeyTextKey), in pickup order

#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// What the HUD screen shows, written by horror_sample.update_hud while Playing.
struct HorrorHudResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // The focused object's prompt key and where it shows; PromptShown is false when nothing is focused or a memo
    // shows.
    bool PromptShown = false;
    bool PromptDisabled = false;
    std::string Prompt;
    core::WorldPosition64 PromptPosition{};
    // The text key of the memo the player looks at, once read.
    bool MemoShown = false;
    std::string MemoText;
    // The text keys of the keys the player carries.
    std::vector<std::string> Keys;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The string-table key of the name of Key: "item.<Key>".
[[nodiscard]] std::string KeyTextKey(core::StringId Key);

// Registers HorrorHudResource, the screen of each state and horror_sample.update_hud (Gameplay, while Playing).
void RegisterHudComponents(gameplay::GameComponentRegistrar& Components);
void RegisterHudSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
