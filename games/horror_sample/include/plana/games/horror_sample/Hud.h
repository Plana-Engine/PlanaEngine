#pragma once

// Hud: what the player sees on screen. Each game state has one screen (ScreenOf), opened when the game enters the
// state and closed when it leaves it: the title, the HUD while playing, and the caught and escaped screens. The game
// never touches UI entities: horror_sample.update_hud writes HorrorHudResource each tick, and the screens' bindings
// (content/ui/*.ui.json) copy its fields. Every string players read is a string-table key
// (content/localization/ko.json).
//   prompt   the selected option's prompt (or disabled reason) from InteractorRuntimeComponent, over the object
//            (UiWorldAnchor)
//   memo     what a memo says (MemoTextKey), while the player keeps looking at a memo they read
//   keys     the keys the player carries (KeyTextKey), in pickup order

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/games/horror_sample/Flow.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// What the HUD screen shows, written by horror_sample.update_hud while Playing.
struct HorrorHudResource {
    static constexpr std::string_view ResourceName = "HorrorHud";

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

// The screen of State ("game://ui/hud.ui.json" for Playing).
[[nodiscard]] std::string_view ScreenOf(HorrorState State);
// The string-table key of the name of Key: "item.<Key>".
[[nodiscard]] std::string KeyTextKey(core::StringId Key);

// Registers HorrorHudResource, horror_sample.update_hud (PostPhysics, after the systems that use interactions, while
// Playing) and, for each state, horror_sample.open_<state>_screen (OnEnter) and horror_sample.close_<state>_screen
// (OnExit).
void RegisterHudComponents(gameplay::GameComponentRegistrar& Components);
void RegisterHudSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
