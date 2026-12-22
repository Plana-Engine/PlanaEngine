#include "Shortcuts.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ViewMenu.h"
#include "plana/core/EnumNames.h"
#include "plana/platform/InputActionMap.h"

namespace plana::editor {

namespace {

std::string JoinKeys(std::span<const platform::KeyCode> Keys) {
    std::string Text;
    for (const platform::KeyCode Key : Keys) {
        if (!Text.empty()) {
            Text += " / ";
        }
        Text += core::EnumName(Key);
    }
    return Text;
}

void AppendKeysRow(
    std::vector<ShortcutInfo>& Out,
    const std::string& Group,
    std::span<const platform::KeyCode> Keys,
    std::string Action
) {
    if (!Keys.empty()) {
        Out.push_back({.Group = Group, .Keys = JoinKeys(Keys), .Action = std::move(Action)});
    }
}

void AppendInputBindings(std::vector<ShortcutInfo>& Out, const platform::InputBindingsParams& Inputs) {
    for (const core::StringId ContextName : Inputs.ListContextNames()) {
        const platform::InputContextBindings* Bindings = Inputs.FindContext(ContextName);
        if (Bindings == nullptr) {
            continue;
        }
        const std::string Group = std::format("Input: {}", ContextName.GetText());
        if (Bindings->Move.has_value()) {
            AppendKeysRow(Out, Group, Bindings->Move->Forward.Keys, "move forward");
            AppendKeysRow(Out, Group, Bindings->Move->Backward.Keys, "move backward");
            AppendKeysRow(Out, Group, Bindings->Move->Left.Keys, "move left");
            AppendKeysRow(Out, Group, Bindings->Move->Right.Keys, "move right");
        }
        std::vector<core::StringId> ActionNames;
        ActionNames.reserve(Bindings->Actions.size());
        for (const auto& [Name, _] : Bindings->Actions) {
            ActionNames.push_back(Name);
        }
        std::ranges::sort(ActionNames, {}, &core::StringId::GetText);
        for (const core::StringId Name : ActionNames) {
            AppendKeysRow(Out, Group, Bindings->Actions.at(Name).Keys, std::string(Name.GetText()));
        }
    }
}

// Exact modifiers, so F5 does not fire while Ctrl is held.
bool ModifiersMatch(const platform::InputFrame& Input, KeyChord Chord) {
    using platform::KeyCode;
    const bool Ctrl = Input.IsKeyDown(KeyCode::LeftControl) || Input.IsKeyDown(KeyCode::RightControl);
    const bool Shift = Input.IsKeyDown(KeyCode::LeftShift) || Input.IsKeyDown(KeyCode::RightShift);
    const bool Alt = Input.IsKeyDown(KeyCode::LeftAlt) || Input.IsKeyDown(KeyCode::RightAlt);
    return Ctrl == Chord.Ctrl && Shift == Chord.Shift && Alt == Chord.Alt;
}

}  // namespace

std::string KeyChordLabel(KeyChord Chord) {
    std::string Label;
    if (Chord.Ctrl) {
        Label += "Ctrl+";
    }
    if (Chord.Shift) {
        Label += "Shift+";
    }
    if (Chord.Alt) {
        Label += "Alt+";
    }
    // The character people look for on the keyboard: "S", "4", "-", not the key code names "KeyS", "Digit4", "Minus".
    using platform::KeyCode;
    constexpr std::array<std::pair<KeyCode, std::string_view>, 3> Characters{
        {{KeyCode::Slash, "/"}, {KeyCode::Minus, "-"}, {KeyCode::Equals, "="}}
    };
    for (const auto& [Key, Character] : Characters) {
        if (Chord.Key == Key) {
            return Label.append(Character);
        }
    }
    std::string_view Name = core::EnumName(Chord.Key);
    for (const std::string_view Prefix : {std::string_view("Key"), std::string_view("Digit")}) {
        if (Name.size() == Prefix.size() + 1 && Name.starts_with(Prefix)) {
            Name.remove_prefix(Prefix.size());
        }
    }
    return Label.append(Name);
}

bool IsChordHeld(const platform::InputFrame& Input, KeyChord Chord) {
    return Input.IsKeyDown(Chord.Key) && ModifiersMatch(Input, Chord);
}

bool WasChordPressed(const platform::InputFrame& Input, KeyChord Chord) {
    return Input.WasKeyPressed(Chord.Key) && ModifiersMatch(Input, Chord);
}

bool ChordRepeat::Fires(const platform::InputFrame& Input, KeyChord Chord, f64 DeltaSec) {
    constexpr f64 DelaySec = 0.275;
    constexpr f64 IntervalSec = 0.05;
    if (WasChordPressed(Input, Chord)) {
        HeldSec = 0.0;
        return true;
    }
    if (!IsChordHeld(Input, Chord)) {
        HeldSec = 0.0;
        return false;
    }
    const auto Repeats = [](f64 Sec) {
        return Sec < DelaySec ? -1.0 : std::floor((Sec - DelaySec) / IntervalSec);
    };
    const f64 Before = Repeats(HeldSec);
    HeldSec += DeltaSec;
    return Repeats(HeldSec) > Before;
}

const EditorShortcut& FindShortcut(ShortcutCommand Command) {
    for (const EditorShortcut& Shortcut : EditorShortcuts) {
        if (Shortcut.Command == Command) {
            return Shortcut;
        }
    }
    return EditorShortcuts.front();
}

std::string ShortcutLabel(ShortcutCommand Command) {
    return KeyChordLabel(FindShortcut(Command).Chord);
}

std::vector<ShortcutInfo> CollectShortcuts(const platform::InputBindingsParams& Inputs) {
    std::vector<ShortcutInfo> Rows;
    Rows.reserve(EditorShortcuts.size());
    for (const EditorShortcut& Shortcut : EditorShortcuts) {
        Rows.push_back(
            {.Group = "Editor",
             .Keys = KeyChordLabel(Shortcut.Chord),
             .Action = Shortcut.Planned ? std::string(Shortcut.Action) + " (planned)" : std::string(Shortcut.Action)}
        );
    }
    AppendViewShortcuts(Rows);
    Rows.push_back({.Group = "Window", .Keys = "F12 / PrintScreen", .Action = "Screenshot to captures/ and clipboard"});
    AppendInputBindings(Rows, Inputs);
    return Rows;
}

std::string DescribeActionKeys(const platform::InputBindingsParams& Inputs, core::StringId Action) {
    // The first key of each binding, the one a keyboard player presses; the recording calls the move vector "move",
    // whose keys are the active context's move binding.
    if (Action == "move"_id) {
        const platform::InputContextBindings* Active = Inputs.FindContext(Inputs.ActiveContext);
        if (Active == nullptr || !Active->Move.has_value()) {
            return {};
        }
        std::string Text;
        for (const platform::InputKeyList* Direction :
             {&Active->Move->Forward, &Active->Move->Left, &Active->Move->Backward, &Active->Move->Right}) {
            if (!Direction->Keys.empty()) {
                Text += Text.empty() ? "" : " ";
                Text += core::EnumName(Direction->Keys.front());
            }
        }
        return Text;
    }
    const std::vector<platform::KeyCode> Keys = Inputs.ListActionKeys(Action);
    return Keys.empty() ? std::string() : std::string(core::EnumName(Keys.front()));
}

}  // namespace plana::editor
