#pragma once

#include <array>
#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {
struct InputBindingsParams;
}

namespace plana::editor {

struct KeyChord {
    platform::KeyCode Key = platform::KeyCode::Count;
    bool Ctrl = false;
    bool Shift = false;
    bool Alt = false;
};

[[nodiscard]] std::string KeyChordLabel(KeyChord Chord);
// True on the frame the chord is pressed. Exact modifiers: F5 does not fire while Ctrl is held.
[[nodiscard]] bool WasChordPressed(const platform::InputFrame& Input, KeyChord Chord);
[[nodiscard]] bool IsChordHeld(const platform::InputFrame& Input, KeyChord Chord);

// A held chord fires again like a held key in a text box: after a short wait, then several times a second.
struct ChordRepeat {
    f64 HeldSec = 0.0;

    [[nodiscard]] bool Fires(const platform::InputFrame& Input, KeyChord Chord, f64 DeltaSec);
};

enum class ShortcutCommand : u8 {
    ShowShortcuts,
    SaveScene,
    TogglePause,
    StopPlay,
    ReloadAll,
    StepOneTick,
    StepBackOneTick,
    RenameSelected,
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
    GizmoMove,
    GizmoRotate,
    GizmoScale,
};

struct EditorShortcut {
    ShortcutCommand Command = ShortcutCommand::ShowShortcuts;
    KeyChord Chord;
    bool Repeat = false;
    bool Planned = false;
    bool InTextInput = false;
    // A key that flies the viewer camera while the right mouse button is held.
    bool FliesCamera = false;
    const char* Action = "";
};

// The one list of Editor keys: EditorSession dispatches from it, the menus take their labels from it and the
// Shortcuts window lists it. Add an Editor key here, never as a bare key check. Only rows marked
// InTextInput work while a text box has focus.
// Function keys belong to the engine and Editor, never to games (input bindings refuse them): F1 help, F2
// rename, F3 next visualization mode, F5 reload all, F6 debug drawing on / off, F7 / F9 step back / step one tick, F8
// play / pause, F11 Immersive mode (game view only, full screen) and F12 screenshot (engine window, CollectShortcuts
// "Window" row). F4 and F10 are free for later commands. Other keys follow the common editors: Alt+P and Pause/Break
// play / pause too, Esc stop, Shift+F1 input back from the game, Ctrl+R reload all, F focus, Ctrl+S save, Ctrl+Z /
// Ctrl+Y undo / redo, Ctrl+D duplicate, Delete delete, W / E / R the move, rotate and scale gizmo.
inline constexpr std::array<EditorShortcut, 26> EditorShortcuts = {{
    {.Command = ShortcutCommand::ShowShortcuts,
     .Chord = {.Key = platform::KeyCode::F1},
     .InTextInput = true,
     .Action = "Show / hide this window"},
    {.Command = ShortcutCommand::RenameSelected,
     .Chord = {.Key = platform::KeyCode::F2},
     .Action = "Rename the selected entity"},
    {.Command = ShortcutCommand::SaveScene,
     .Chord = {.Key = platform::KeyCode::KeyS, .Ctrl = true},
     .InTextInput = true,
     .Action = "Save scene and changed tuning"},
    {.Command = ShortcutCommand::CycleVisualization,
     .Chord = {.Key = platform::KeyCode::F3},
     .Action = "Next visualization mode (View > Visualization Mode)"},
    {.Command = ShortcutCommand::ReloadAll,
     .Chord = {.Key = platform::KeyCode::F5},
     .Action = "Reload all: re-read every watched file and the asset manifest (when Hot Reload missed a change)"},
    {.Command = ShortcutCommand::ReloadAll,
     .Chord = {.Key = platform::KeyCode::KeyR, .Ctrl = true},
     .Action = "Reload all: re-read every watched file and the asset manifest (when Hot Reload missed a change)"},
    {.Command = ShortcutCommand::ToggleDebugDraw,
     .Chord = {.Key = platform::KeyCode::F6},
     .Action = "Debug drawing on / off (View > Show: colliders, skeleton, ...)"},
    {.Command = ShortcutCommand::StepBackOneTick,
     .Chord = {.Key = platform::KeyCode::F7},
     .Repeat = true,
     .Action = "Step back 1 tick (paused: rewinds by replaying from the scene start)"},
    {.Command = ShortcutCommand::TogglePause,
     .Chord = {.Key = platform::KeyCode::F8},
     .Action = "Play / pause simulation"},
    {.Command = ShortcutCommand::StopPlay,
     .Chord = {.Key = platform::KeyCode::Escape},
     .Action = "Stop: back to the world at Play, unsaved edits kept (also takes the input back from the game)"},
    {.Command = ShortcutCommand::StepOneTick,
     .Chord = {.Key = platform::KeyCode::F9},
     .Repeat = true,
     .Action = "Step 1 tick (pauses first; hold to repeat)"},
    {.Command = ShortcutCommand::TogglePause,
     .Chord = {.Key = platform::KeyCode::KeyP, .Alt = true},
     .Action = "Play / pause simulation"},
    {.Command = ShortcutCommand::TogglePause,
     .Chord = {.Key = platform::KeyCode::Pause},
     .Action = "Play / pause simulation (Pause/Break key)"},
    {.Command = ShortcutCommand::PlaySlower,
     .Chord = {.Key = platform::KeyCode::Minus, .Ctrl = true},
     .Action = "Play slower"},
    {.Command = ShortcutCommand::PlayFaster,
     .Chord = {.Key = platform::KeyCode::Equals, .Ctrl = true},
     .Action = "Play faster"},
    {.Command = ShortcutCommand::FocusSelection,
     .Chord = {.Key = platform::KeyCode::KeyF},
     .Action = "Focus: move the viewer camera to the selected entity (while paused or editing)"},
    {.Command = ShortcutCommand::GizmoMove,
     .Chord = {.Key = platform::KeyCode::KeyW},
     .FliesCamera = true,
     .Action = "Move the selected entity (hold Ctrl while dragging to snap)"},
    {.Command = ShortcutCommand::GizmoRotate,
     .Chord = {.Key = platform::KeyCode::KeyE},
     .FliesCamera = true,
     .Action = "Rotate the selected entity (hold Ctrl while dragging to snap)"},
    {.Command = ShortcutCommand::GizmoScale,
     .Chord = {.Key = platform::KeyCode::KeyR},
     .FliesCamera = true,
     .Action = "Scale the selected entity (hold Ctrl while dragging to snap)"},
    {.Command = ShortcutCommand::Undo,
     .Chord = {.Key = platform::KeyCode::KeyZ, .Ctrl = true},
     .Repeat = true,
     .Action = "Undo the newest edit, yours or an AI's"},
    {.Command = ShortcutCommand::Redo,
     .Chord = {.Key = platform::KeyCode::KeyY, .Ctrl = true},
     .Repeat = true,
     .Action = "Redo the edit you last undid"},
    {.Command = ShortcutCommand::DuplicateSelected,
     .Chord = {.Key = platform::KeyCode::KeyD, .Ctrl = true},
     .Action = "Duplicate the selected entity"},
    {.Command = ShortcutCommand::DeleteSelected,
     .Chord = {.Key = platform::KeyCode::Delete},
     .Action = "Delete the selected entity"},
    {.Command = ShortcutCommand::NewAiChat,
     .Chord = {.Key = platform::KeyCode::KeyN, .Ctrl = true},
     .InTextInput = true,
     .Action = "New AI chat (ends the current conversation)"},
    {.Command = ShortcutCommand::ReleaseViewportFocus,
     .Chord = {.Key = platform::KeyCode::F1, .Shift = true},
     .Action = "Return input from the game to Editor (click the 3D Viewport to give it back)"},
    {.Command = ShortcutCommand::ToggleImmersive,
     .Chord = {.Key = platform::KeyCode::F11},
     .InTextInput = true,
     .Action = "Immersive: game view only, full screen (again: Editor back)"},
}};

[[nodiscard]] consteval bool ShortcutChordsAreUnique() {
    for (usize First = 0; First < EditorShortcuts.size(); ++First) {
        for (usize Second = First + 1; Second < EditorShortcuts.size(); ++Second) {
            const KeyChord& A = EditorShortcuts[First].Chord;
            const KeyChord& B = EditorShortcuts[Second].Chord;
            if (A.Key == B.Key && A.Ctrl == B.Ctrl && A.Shift == B.Shift && A.Alt == B.Alt) {
                return false;
            }
        }
    }
    return true;
}
static_assert(ShortcutChordsAreUnique(), "two EditorShortcuts rows share a key");

[[nodiscard]] const EditorShortcut& FindShortcut(ShortcutCommand Command);
[[nodiscard]] std::string ShortcutLabel(ShortcutCommand Command);

[[nodiscard]] std::vector<ShortcutInfo> CollectShortcuts(const platform::InputBindingsParams& Inputs);
// The first key bound to a game input action (InputBindingsParams::ListActionKeys) as text: "Space", or
// "KeyW KeyA KeyS KeyD" for move; empty when no context binds it.
[[nodiscard]] std::string DescribeActionKeys(const platform::InputBindingsParams& Inputs, core::StringId Action);

}  // namespace plana::editor
