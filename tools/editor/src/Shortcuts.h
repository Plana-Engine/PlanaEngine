#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "plana/core/StringId.h"
#include "plana/core/Types.h"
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

    [[nodiscard]] constexpr bool operator==(const KeyChord&) const = default;
    // A chord without a key: the command has no shortcut.
    [[nodiscard]] constexpr bool IsBound() const noexcept {
        return Key != platform::KeyCode::Count;
    }
};

// "Ctrl+S"; empty for a chord without a key. ParseKeyChord reads it back.
[[nodiscard]] std::string KeyChordLabel(KeyChord Chord);
[[nodiscard]] std::optional<KeyChord> ParseKeyChord(std::string_view Label);
// The chord a person pressed this frame to choose a shortcut: a keyboard key with the modifiers held.
[[nodiscard]] std::optional<KeyChord> FindPressedChord(const platform::InputFrame& Input);
// A key that types text or moves something by itself: no Ctrl or Alt, and not a function key.
[[nodiscard]] bool IsPlainChord(KeyChord Chord);
// A chord that a text field with the focus uses itself; it has something to take back once it holds text.
[[nodiscard]] bool IsTextFieldChord(KeyChord Chord, bool HoldsText, bool HasUndoneTyping);
// True on the frame the chord is pressed. Exact modifiers: F5 does not fire while Ctrl is held.
[[nodiscard]] bool WasChordPressed(const platform::InputFrame& Input, KeyChord Chord);
[[nodiscard]] bool IsChordHeld(const platform::InputFrame& Input, KeyChord Chord);

// A key no shortcut can end with, such as Caps Lock or a gamepad button; not a modifier or a mouse button.
[[nodiscard]] bool WasUnusableKeyPressed(const platform::InputFrame& Input);

// A held chord fires again like a held key in a text box: after a short wait, then several times a second.
struct ChordRepeat {
    f64 HeldSec = 0.0;
    KeyChord Pressed;

    [[nodiscard]] bool Fires(const platform::InputFrame& Input, KeyChord Chord, f64 DeltaSec);
};

enum class ShortcutCommand : u8 {
    ShowHelp,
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
    SelectAll,
    CopySelected,
    CutSelected,
    PasteCopied,
    PlaySlower,
    PlayFaster,
    NewAiChat,
    ReleaseViewportFocus,
    ToggleImmersive,
    GizmoMove,
    GizmoRotate,
    GizmoScale,
    CaptureViewport,
    ToggleRecording,
    SearchCommands,
    OpenPreferences,
    OpenProjectSettings,
    ViewWireframe,
    ViewUnlit,
    ViewLit,
    ViewDetailLighting,
    ViewLightingOnly,
    ViewLightComplexity,
    ViewPerspective,
    ViewTop,
    ViewFront,
    ViewSide,
    SnapToFloor,
    ToggleHidden,
};

// The headings of the key list in Editor Preferences, in their order.
enum class ShortcutGroup : u8 {
    General,
    Edit,
    Play,
    View,
};

struct EditorShortcut {
    ShortcutCommand Command = ShortcutCommand::ShowHelp;
    // The row's key in the preferences file and in {keys:...} of the help text; never rename one people may have saved.
    std::string_view Name;
    ShortcutGroup Group = ShortcutGroup::General;
    // The key it starts with; EditorKeymap holds the one the person chose.
    KeyChord Chord;
    bool Repeat = false;
    bool InDialog = false;
    bool WhileGameHasInput = false;
    // The only way out of a state: Preferences changes its key but never leaves it without one.
    bool Required = false;
    // The string key of what it does.
    const char* Action = "";
};

// The one list of Editor keys: EditorKeymap starts from it, EditorSession dispatches from it and Editor Preferences
// lists it. Add an Editor key here, never as a bare key check. While a text box has the focus its own keys
// (IsTextFieldChord) stay with it. Only rows marked InDialog work while a dialog is open, and only rows marked
// WhileGameHasInput while the game plays with the input: every other key, function keys included, is then the game's.
inline constexpr std::array<EditorShortcut, 49> EditorShortcuts = {{
    {.Command = ShortcutCommand::ShowHelp,
     .Name = "show_help",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::F1},
     .Action = "editor.shortcut.show_help"},
    {.Command = ShortcutCommand::SearchCommands,
     .Name = "search_commands",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::KeyP, .Ctrl = true},
     .Action = "editor.shortcut.search_commands"},
    {.Command = ShortcutCommand::OpenPreferences,
     .Name = "open_preferences",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::Comma, .Ctrl = true},
     .Action = "editor.shortcut.open_preferences"},
    {.Command = ShortcutCommand::OpenProjectSettings,
     .Name = "open_project_settings",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::Comma, .Ctrl = true, .Shift = true},
     .Action = "editor.shortcut.open_project_settings"},
    {.Command = ShortcutCommand::RenameSelected,
     .Name = "rename_selected",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::F2},
     .Action = "editor.shortcut.rename_selected"},
    {.Command = ShortcutCommand::SaveScene,
     .Name = "save_scene",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::KeyS, .Ctrl = true},
     .InDialog = true,
     .Action = "editor.shortcut.save_scene"},
    {.Command = ShortcutCommand::CycleVisualization,
     .Name = "next_visualization",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::F3},
     .Action = "editor.shortcut.next_visualization"},
    {.Command = ShortcutCommand::ReloadAll,
     .Name = "reload_all",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::F5},
     .Action = "editor.shortcut.reload_all"},
    {.Command = ShortcutCommand::ReloadAll,
     .Name = "reload_all_second",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::KeyR, .Ctrl = true},
     .Action = "editor.shortcut.reload_all_second"},
    {.Command = ShortcutCommand::ToggleDebugDraw,
     .Name = "toggle_debug_draw",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::F6},
     .Action = "editor.shortcut.toggle_debug_draw"},
    {.Command = ShortcutCommand::StepBackOneTick,
     .Name = "step_back",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::F7},
     .Repeat = true,
     .Action = "editor.shortcut.step_back"},
    {.Command = ShortcutCommand::TogglePause,
     .Name = "play_pause",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::F8},
     .Action = "editor.shortcut.play_pause"},
    {.Command = ShortcutCommand::TogglePause,
     .Name = "play_pause_in_game",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::F8, .Shift = true},
     .WhileGameHasInput = true,
     .Action = "editor.shortcut.play_pause_in_game"},
    {.Command = ShortcutCommand::StopPlay,
     .Name = "stop",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::Escape, .Shift = true},
     .WhileGameHasInput = true,
     .Action = "editor.shortcut.stop"},
    {.Command = ShortcutCommand::StepOneTick,
     .Name = "step",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::F9},
     .Repeat = true,
     .Action = "editor.shortcut.step"},
    {.Command = ShortcutCommand::TogglePause,
     .Name = "play_pause_second",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::KeyP, .Alt = true},
     .Action = "editor.shortcut.play_pause_second"},
    {.Command = ShortcutCommand::TogglePause,
     .Name = "play_pause_third",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::Pause},
     .Action = "editor.shortcut.play_pause_third"},
    {.Command = ShortcutCommand::PlaySlower,
     .Name = "play_slower",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::Minus, .Ctrl = true},
     .Action = "editor.shortcut.play_slower"},
    {.Command = ShortcutCommand::PlayFaster,
     .Name = "play_faster",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::Equals, .Ctrl = true},
     .Action = "editor.shortcut.play_faster"},
    {.Command = ShortcutCommand::FocusSelection,
     .Name = "focus_selection",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyF},
     .Action = "editor.shortcut.focus_selection"},
    {.Command = ShortcutCommand::GizmoMove,
     .Name = "gizmo_move",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyW},
     .Action = "editor.shortcut.gizmo_move"},
    {.Command = ShortcutCommand::GizmoRotate,
     .Name = "gizmo_rotate",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyE},
     .Action = "editor.shortcut.gizmo_rotate"},
    {.Command = ShortcutCommand::GizmoScale,
     .Name = "gizmo_scale",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyR},
     .Action = "editor.shortcut.gizmo_scale"},
    {.Command = ShortcutCommand::Undo,
     .Name = "undo",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyZ, .Ctrl = true},
     .Repeat = true,
     .Action = "editor.shortcut.undo"},
    {.Command = ShortcutCommand::Redo,
     .Name = "redo",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyY, .Ctrl = true},
     .Repeat = true,
     .Action = "editor.shortcut.redo"},
    {.Command = ShortcutCommand::Redo,
     .Name = "redo_second",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyZ, .Ctrl = true, .Shift = true},
     .Repeat = true,
     .Action = "editor.shortcut.redo_second"},
    {.Command = ShortcutCommand::SelectAll,
     .Name = "select_all",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyA, .Ctrl = true},
     .Action = "editor.shortcut.select_all"},
    {.Command = ShortcutCommand::CopySelected,
     .Name = "copy_selected",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyC, .Ctrl = true},
     .Action = "editor.shortcut.copy_selected"},
    {.Command = ShortcutCommand::CutSelected,
     .Name = "cut_selected",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyX, .Ctrl = true},
     .Action = "editor.shortcut.cut_selected"},
    {.Command = ShortcutCommand::PasteCopied,
     .Name = "paste_copied",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyV, .Ctrl = true},
     .Action = "editor.shortcut.paste_copied"},
    {.Command = ShortcutCommand::DuplicateSelected,
     .Name = "duplicate_selected",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyD, .Ctrl = true},
     .Action = "editor.shortcut.duplicate_selected"},
    {.Command = ShortcutCommand::DeleteSelected,
     .Name = "delete_selected",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::Delete},
     .Action = "editor.shortcut.delete_selected"},
    {.Command = ShortcutCommand::NewAiChat,
     .Name = "new_ai_chat",
     .Group = ShortcutGroup::General,
     .Chord = {.Key = platform::KeyCode::KeyN, .Ctrl = true},
     .Action = "editor.shortcut.new_ai_chat"},
    {.Command = ShortcutCommand::ReleaseViewportFocus,
     .Name = "release_game_input",
     .Group = ShortcutGroup::Play,
     .Chord = {.Key = platform::KeyCode::F1, .Shift = true},
     .WhileGameHasInput = true,
     .Required = true,
     .Action = "editor.shortcut.release_game_input"},
    {.Command = ShortcutCommand::ToggleImmersive,
     .Name = "immersive",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::Enter, .Alt = true},
     .WhileGameHasInput = true,
     .Required = true,
     .Action = "editor.shortcut.immersive"},
    {.Command = ShortcutCommand::CaptureViewport,
     .Name = "capture_viewport",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::F11, .Shift = true},
     .WhileGameHasInput = true,
     .Action = "editor.shortcut.capture_viewport"},
    {.Command = ShortcutCommand::ToggleRecording,
     .Name = "record_viewport",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::F12, .Shift = true},
     .WhileGameHasInput = true,
     .Action = "editor.shortcut.record_viewport"},
    {.Command = ShortcutCommand::ViewWireframe,
     .Name = "view_wireframe",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::Digit2, .Alt = true},
     .Action = "editor.shortcut.view_wireframe"},
    {.Command = ShortcutCommand::ViewUnlit,
     .Name = "view_unlit",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::Digit3, .Alt = true},
     .Action = "editor.shortcut.view_unlit"},
    {.Command = ShortcutCommand::ViewLit,
     .Name = "view_lit",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::Digit4, .Alt = true},
     .Action = "editor.shortcut.view_lit"},
    {.Command = ShortcutCommand::ViewDetailLighting,
     .Name = "view_detail_lighting",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::Digit5, .Alt = true},
     .Action = "editor.shortcut.view_detail_lighting"},
    {.Command = ShortcutCommand::ViewLightingOnly,
     .Name = "view_lighting_only",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::Digit6, .Alt = true},
     .Action = "editor.shortcut.view_lighting_only"},
    {.Command = ShortcutCommand::ViewLightComplexity,
     .Name = "view_light_complexity",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::Digit7, .Alt = true},
     .Action = "editor.shortcut.view_light_complexity"},
    {.Command = ShortcutCommand::ViewPerspective,
     .Name = "view_perspective",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::KeyG, .Alt = true},
     .Action = "editor.shortcut.view_perspective"},
    {.Command = ShortcutCommand::ViewTop,
     .Name = "view_top",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::KeyJ, .Alt = true},
     .Action = "editor.shortcut.view_top"},
    {.Command = ShortcutCommand::ViewFront,
     .Name = "view_front",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::KeyH, .Alt = true},
     .Action = "editor.shortcut.view_front"},
    {.Command = ShortcutCommand::ViewSide,
     .Name = "view_side",
     .Group = ShortcutGroup::View,
     .Chord = {.Key = platform::KeyCode::KeyK, .Alt = true},
     .Action = "editor.shortcut.view_side"},
    {.Command = ShortcutCommand::SnapToFloor,
     .Name = "snap_to_floor",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::End},
     .Action = "editor.shortcut.snap_to_floor"},
    {.Command = ShortcutCommand::ToggleHidden,
     .Name = "hide_selected",
     .Group = ShortcutGroup::Edit,
     .Chord = {.Key = platform::KeyCode::KeyH},
     .Action = "editor.shortcut.hide_selected"},
}};

[[nodiscard]] consteval bool ShortcutRowsAreUnique() {
    for (usize First = 0; First < EditorShortcuts.size(); ++First) {
        for (usize Second = First + 1; Second < EditorShortcuts.size(); ++Second) {
            if (EditorShortcuts[First].Chord == EditorShortcuts[Second].Chord ||
                EditorShortcuts[First].Name == EditorShortcuts[Second].Name) {
                return false;
            }
        }
    }
    return true;
}
static_assert(ShortcutRowsAreUnique(), "two EditorShortcuts rows share a key or a name");

// The string key of why Shortcut cannot have the key Chord; empty when it can.
[[nodiscard]] std::string_view ExplainRefusedChord(const EditorShortcut& Shortcut, KeyChord Chord);

// The first key bound to a game input action (InputBindingsParams::ListActionKeys) as text: "Space", or
// "KeyW KeyA KeyS KeyD" for move; empty when no context binds it.
[[nodiscard]] std::string DescribeActionKeys(
    const platform::InputBindingsParams& Inputs,
    core::StringId ContextName,
    core::StringId Action
);

}  // namespace plana::editor
