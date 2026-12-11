#pragma once

#include <imgui.h>

#include <array>
#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/devtools/DevToolsApp.h"

namespace plana::platform {
class InputActionMap;
}

namespace plana::devtools {

// A key plus the modifiers that must be held with it. The menu labels and the Shortcuts window spell it with
// KeyChordLabel, so a key changed here changes everywhere it is shown.
struct KeyChord {
    ImGuiKey Key = ImGuiKey_None;
    bool Ctrl = false;
    bool Shift = false;
    bool Alt = false;
};

// "Ctrl+S", "Alt+4", "F5", "Ctrl+-", "Escape".
[[nodiscard]] std::string KeyChordLabel(KeyChord Chord);
// True on the frame the chord is pressed (and on key repeat when Repeat). Exact modifiers: F5 does not fire while
// Ctrl is held. Call between ImGui::NewFrame and the end of the frame, outside text input.
[[nodiscard]] bool WasChordPressed(KeyChord Chord, bool Repeat);

enum class DevToolsCommand : u8 {
    ShowShortcuts,
    SaveScene,
    TogglePause,
    StopPlay,
    ReloadAll,
    StepOneTick,
    StepBackOneTick,
    RenameSelected,
    ToggleEject,
    CycleVisualization,
    ToggleDebugDraw,
    FocusSelection,
    Undo,
    Redo,
    DuplicateSelected,
    DeleteSelected,
    PlaySlower,
    PlayFaster,
    NewAiChat,
    ReleaseViewportFocus,
    ToggleImmersive,
};

struct DevToolsShortcut {
    DevToolsCommand Command = DevToolsCommand::ShowShortcuts;
    KeyChord Chord;
    // Fires again while the key is held (Step 1 Tick).
    bool Repeat = false;
    // Key held for a command that does not exist yet: listed (with "(planned)") and checked for collisions, but
    // pressing it does nothing and its menu item is disabled.
    bool Planned = false;
    // Also fires while a text box has the keyboard (typing in the AI chat). Off for every key a text box uses itself
    // (letters, Delete, Ctrl+Z / Ctrl+Y), so typing never runs a command.
    bool InTextInput = false;
    const char* Action = "";
};

// The one list of DevTools keys: DevToolsSession dispatches from it, the menus take their labels from it and the
// Shortcuts window lists it. Add a DevTools key here, never as a bare ImGui::IsKeyPressed call. Only rows marked
// InTextInput work while a text box has focus.
// Function keys follow common editor use and belong to the engine and DevTools, never to games (input_actions files
// reject them): F1 help, F2 rename, F3 next visualization mode, F4 / F5 / F6 step back / play-pause / step,
// Shift+F5 / Esc stop, Shift+F1 input back from the game, F7 debug drawing on / off, F8 eject from / possess the
// player, F11 Immersive mode (game view only, full screen) and F12 screenshot (engine window, CollectShortcuts "Window"
// row). F9 and F10 are free for later commands. Other keys follow the common editors: Alt+P and Pause/Break play /
// pause, Ctrl+R reload all, F focus, Ctrl+S save, Ctrl+Z / Ctrl+Y undo / redo, Ctrl+D duplicate, Delete delete.
inline constexpr std::array<DevToolsShortcut, 24> DevToolsShortcuts = {{
    {.Command = DevToolsCommand::ShowShortcuts,
     .Chord = {.Key = ImGuiKey_F1},
     .InTextInput = true,
     .Action = "Show / hide this window"},
    {.Command = DevToolsCommand::RenameSelected,
     .Chord = {.Key = ImGuiKey_F2},
     .Planned = true,
     .Action = "Rename the selected entity"},
    {.Command = DevToolsCommand::SaveScene,
     .Chord = {.Key = ImGuiKey_S, .Ctrl = true},
     .InTextInput = true,
     .Action = "Save scene and changed tuning"},
    {.Command = DevToolsCommand::CycleVisualization,
     .Chord = {.Key = ImGuiKey_F3},
     .Action = "Next visualization mode (View > Visualization Mode)"},
    {.Command = DevToolsCommand::StepBackOneTick,
     .Chord = {.Key = ImGuiKey_F4},
     .Repeat = true,
     .Planned = true,
     .Action = "Step back 1 tick (needs tick snapshots)"},
    {.Command = DevToolsCommand::TogglePause, .Chord = {.Key = ImGuiKey_F5}, .Action = "Play / pause simulation"},
    // Unreal's Play key, as a second binding (the menus show the first row of a command).
    {.Command = DevToolsCommand::TogglePause,
     .Chord = {.Key = ImGuiKey_P, .Alt = true},
     .Action = "Play / pause simulation"},
    {.Command = DevToolsCommand::TogglePause,
     .Chord = {.Key = ImGuiKey_Pause},
     .Action = "Play / pause simulation (Pause/Break key)"},
    // Esc stops play as in Unreal's Play In Editor; while the scene is not played it only takes the input back from
    // the game. Shift+F5 (Visual Studio's Stop Debugging) is the second binding. Shipping games keep Esc.
    {.Command = DevToolsCommand::StopPlay,
     .Chord = {.Key = ImGuiKey_Escape},
     .Action = "Stop: reopen the scene from its file, paused (also takes the input back from the game)"},
    {.Command = DevToolsCommand::StopPlay,
     .Chord = {.Key = ImGuiKey_F5, .Shift = true},
     .Action = "Stop: reopen the scene from its file, paused"},
    {.Command = DevToolsCommand::StepOneTick,
     .Chord = {.Key = ImGuiKey_F6},
     .Repeat = true,
     .Action = "Step 1 tick (pauses first; hold to repeat)"},
    {.Command = DevToolsCommand::ToggleDebugDraw,
     .Chord = {.Key = ImGuiKey_F7},
     .Action = "Debug drawing on / off (View > Show: colliders, skeleton, ...)"},
    // As in Unreal's Play In Editor: the game keeps running while a free-fly viewer replaces the game camera and the
    // mouse is free to pick; pressed again, the player gets control back. Needs a viewer camera apart from the game's.
    {.Command = DevToolsCommand::ToggleEject,
     .Chord = {.Key = ImGuiKey_F8},
     .Planned = true,
     .Action = "Eject from the player / possess it again"},
    {.Command = DevToolsCommand::PlaySlower, .Chord = {.Key = ImGuiKey_Minus, .Ctrl = true}, .Action = "Play slower"},
    {.Command = DevToolsCommand::PlayFaster, .Chord = {.Key = ImGuiKey_Equal, .Ctrl = true}, .Action = "Play faster"},
    // Planned with the edit command layer (one command for people and the AI, one undo history) and a
    // viewer camera DevTools can move.
    {.Command = DevToolsCommand::FocusSelection,
     .Chord = {.Key = ImGuiKey_F},
     .Planned = true,
     .Action = "Move the camera to the selected entity"},
    {.Command = DevToolsCommand::Undo, .Chord = {.Key = ImGuiKey_Z, .Ctrl = true}, .Planned = true, .Action = "Undo"},
    {.Command = DevToolsCommand::Redo, .Chord = {.Key = ImGuiKey_Y, .Ctrl = true}, .Planned = true, .Action = "Redo"},
    {.Command = DevToolsCommand::DuplicateSelected,
     .Chord = {.Key = ImGuiKey_D, .Ctrl = true},
     .Planned = true,
     .Action = "Duplicate the selected entity"},
    {.Command = DevToolsCommand::DeleteSelected,
     .Chord = {.Key = ImGuiKey_Delete},
     .Planned = true,
     .Action = "Delete the selected entity"},
    {.Command = DevToolsCommand::ReloadAll,
     .Chord = {.Key = ImGuiKey_R, .Ctrl = true},
     .Action = "Reload all: re-read every watched file and the asset manifest (when Hot Reload missed a change)"},
    {.Command = DevToolsCommand::NewAiChat,
     .Chord = {.Key = ImGuiKey_N, .Ctrl = true},
     .InTextInput = true,
     .Action = "New AI chat (ends the current conversation)"},
    // Takes the input back from the game view without stopping, as Unreal's Shift+F1.
    {.Command = DevToolsCommand::ReleaseViewportFocus,
     .Chord = {.Key = ImGuiKey_F1, .Shift = true},
     .Action = "Return input from the game to DevTools (click the 3D Viewport to give it back)"},
    // Unreal's Immersive mode: the game view fills the screen, every DevTools panel hides and the window goes full
    // screen; pressed again, both come back. DevTools takes F11 from the engine window, which toggles full screen
    // only (Platform::SetFullScreenKeyEnabled).
    {.Command = DevToolsCommand::ToggleImmersive,
     .Chord = {.Key = ImGuiKey_F11},
     .InTextInput = true,
     .Action = "Immersive: game view only, full screen (again: DevTools back)"},
}};

// One key runs one DevTools command: a second row on the same chord does not compile.
[[nodiscard]] consteval bool ShortcutChordsAreUnique() {
    for (usize First = 0; First < DevToolsShortcuts.size(); ++First) {
        for (usize Second = First + 1; Second < DevToolsShortcuts.size(); ++Second) {
            const KeyChord& A = DevToolsShortcuts[First].Chord;
            const KeyChord& B = DevToolsShortcuts[Second].Chord;
            if (A.Key == B.Key && A.Ctrl == B.Ctrl && A.Shift == B.Shift && A.Alt == B.Alt) {
                return false;
            }
        }
    }
    return true;
}
static_assert(ShortcutChordsAreUnique(), "two DevToolsShortcuts rows share a key");

// The command's first row: what its menu item and tooltips show.
[[nodiscard]] const DevToolsShortcut& FindShortcut(DevToolsCommand Command);
// Menu label of the command's keys ("Ctrl+S").
[[nodiscard]] std::string ShortcutLabel(DevToolsCommand Command);

// Everything the Shortcuts window lists, in order: DevTools keys, View keys, engine window keys, then the live game
// input bindings (every context of Inputs, so a binding edited in input_actions.json shows after Hot Reload).
[[nodiscard]] std::vector<ShortcutInfo> CollectShortcuts(const platform::InputActionMap& Inputs);

// The Shortcuts window (F1, Help > Shortcuts). Draws nothing while Open is false; the close button clears it.
void DrawShortcutsWindow(bool& Open, const platform::InputActionMap& Inputs);

}  // namespace plana::devtools
