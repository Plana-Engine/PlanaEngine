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

namespace plana::world {
class EngineTuningStore;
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

// "Ctrl+S", "Alt+4", "F9", "Ctrl+/", "Escape".
[[nodiscard]] std::string KeyChordLabel(KeyChord Chord);
// True on the frame the chord is pressed (and on key repeat when Repeat). Exact modifiers: F9 does not fire while
// Ctrl is held. Call between ImGui::NewFrame and the end of the frame, outside text input.
[[nodiscard]] bool WasChordPressed(KeyChord Chord, bool Repeat);

enum class DevToolsCommand : u8 {
    ShowShortcuts,
    SaveScene,
    TogglePause,
    StepOneTick,
    PlaySlower,
    PlayFaster,
    NewAiChat,
    ReleaseViewportFocus,
};

struct DevToolsShortcut {
    DevToolsCommand Command = DevToolsCommand::ShowShortcuts;
    KeyChord Chord;
    // Fires again while the key is held (Step 1 Tick).
    bool Repeat = false;
    const char* Action = "";
};

// The one list of DevTools keys: DevToolsSession dispatches from it, the menus take their labels from it and the
// Shortcuts window lists it. Add a DevTools key here, never as a bare ImGui::IsKeyPressed call. Ctrl chords also
// work while a text box has focus (typing in the AI chat); the others only outside text input.
inline constexpr std::array<DevToolsShortcut, 8> DevToolsShortcuts = {{
    // Not F1: the planned in-game overlay of the plain game window takes F1 (ROADMAP "플레이 모드").
    {.Command = DevToolsCommand::ShowShortcuts,
     .Chord = {.Key = ImGuiKey_Slash, .Ctrl = true},
     .Action = "Show / hide this window"},
    {.Command = DevToolsCommand::SaveScene,
     .Chord = {.Key = ImGuiKey_S, .Ctrl = true},
     .Action = "Save scene and changed tuning"},
    {.Command = DevToolsCommand::TogglePause, .Chord = {.Key = ImGuiKey_F9}, .Action = "Pause / resume simulation"},
    {.Command = DevToolsCommand::StepOneTick,
     .Chord = {.Key = ImGuiKey_F10},
     .Repeat = true,
     .Action = "Step 1 tick (pauses first; hold to repeat)"},
    {.Command = DevToolsCommand::PlaySlower, .Chord = {.Key = ImGuiKey_F7}, .Action = "Play slower"},
    {.Command = DevToolsCommand::PlayFaster, .Chord = {.Key = ImGuiKey_F8}, .Action = "Play faster"},
    {.Command = DevToolsCommand::NewAiChat,
     .Chord = {.Key = ImGuiKey_N, .Ctrl = true},
     .Action = "New AI chat (ends the current conversation)"},
    // Leaves the game viewport, as in Unity's Game view. That Esc does not reach the game (DevToolsApp.cpp
    // UpdateViewportFocus); its ui_cancel still has Backspace and the gamepad.
    {.Command = DevToolsCommand::ReleaseViewportFocus,
     .Chord = {.Key = ImGuiKey_Escape},
     .Action = "Return input from the game to DevTools (click the 3D Viewport to give it back)"},
}};

[[nodiscard]] const DevToolsShortcut& FindShortcut(DevToolsCommand Command);
// Menu label of the command's keys ("Ctrl+S").
[[nodiscard]] std::string ShortcutLabel(DevToolsCommand Command);

// Everything the Shortcuts window lists, in order: DevTools keys, View keys, engine window keys, then the live game
// input bindings (every context of Inputs, so a binding edited in input_actions.json shows after Hot Reload).
[[nodiscard]] std::vector<ShortcutInfo> CollectShortcuts(const platform::InputActionMap& Inputs);

// The Shortcuts window (Ctrl+/, Help > Shortcuts). Draws nothing while Open is false; the close button clears it.
void DrawShortcutsWindow(bool& Open, const platform::InputActionMap& Inputs);

}  // namespace plana::devtools
