#include "Shortcuts.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"

namespace plana::editor {

namespace {

// The character people look for on the keyboard, for keys whose code is a word: "-", not "Minus".
constexpr std::array<std::pair<platform::KeyCode, std::string_view>, 11> KeyCharacters{
    {{platform::KeyCode::Slash, "/"},
     {platform::KeyCode::Minus, "-"},
     {platform::KeyCode::Equals, "="},
     {platform::KeyCode::Comma, ","},
     {platform::KeyCode::Period, "."},
     {platform::KeyCode::Semicolon, ";"},
     {platform::KeyCode::Apostrophe, "'"},
     {platform::KeyCode::Grave, "`"},
     {platform::KeyCode::LeftBracket, "["},
     {platform::KeyCode::RightBracket, "]"},
     {platform::KeyCode::Backslash, "\\"}}
};

// "S" and "4", not the key code names "KeyS" and "Digit4".
std::string_view KeyLabel(platform::KeyCode Key) {
    for (const auto& [Code, Character] : KeyCharacters) {
        if (Key == Code) {
            return Character;
        }
    }
    std::string_view Name = core::EnumName(Key);
    for (const std::string_view Prefix : {std::string_view("Key"), std::string_view("Digit")}) {
        if (Name.size() == Prefix.size() + 1 && Name.starts_with(Prefix)) {
            Name.remove_prefix(Prefix.size());
        }
    }
    return Name;
}

// Keyboard keys a chord can end with: modifiers only go before it, and the mouse and gamepad are not shortcuts.
bool IsShortcutKey(platform::KeyCode Key) {
    using platform::KeyCode;
    const bool Pointer = Key >= KeyCode::MouseLeft && Key <= KeyCode::GamepadDpadRight;
    return !platform::IsModifierKey(Key) && !Pointer && Key != KeyCode::CapsLock && Key != KeyCode::Count;
}

struct HeldModifiers {
    bool Ctrl = false;
    bool Shift = false;
    bool Alt = false;
};

HeldModifiers FindModifiers(const platform::KeySet& Down) {
    using platform::KeyCode;
    return {
        .Ctrl = Down.Contains(KeyCode::LeftControl) || Down.Contains(KeyCode::RightControl),
        .Shift = Down.Contains(KeyCode::LeftShift) || Down.Contains(KeyCode::RightShift),
        .Alt = Down.Contains(KeyCode::LeftAlt) || Down.Contains(KeyCode::RightAlt),
    };
}

const platform::KeySet& KeysAtPress(const platform::InputFrame& Input) {
    return Input.KeysDownAtPress.has_value() ? *Input.KeysDownAtPress : Input.KeysDown;
}

// Any key that has the letter of Key on it.
bool ContainsLabel(const platform::KeySet& Keys, platform::KeyCode Key) {
    return std::ranges::any_of(core::EnumValues<platform::KeyCode>, [&](platform::KeyCode Place) {
        return Keys.Contains(Place) && platform::ReadKeyLabel(Place) == Key;
    });
}

// Exact modifiers, so F5 does not fire while Ctrl is held.
bool ModifiersMatch(const platform::KeySet& Down, KeyChord Chord) {
    const HeldModifiers Held = FindModifiers(Down);
    return Held.Ctrl == Chord.Ctrl && Held.Shift == Chord.Shift && Held.Alt == Chord.Alt;
}

}  // namespace

std::string KeyChordLabel(KeyChord Chord) {
    std::string Label;
    if (!Chord.IsBound()) {
        return Label;
    }
    if (Chord.Ctrl) {
        Label += "Ctrl+";
    }
    if (Chord.Shift) {
        Label += "Shift+";
    }
    if (Chord.Alt) {
        Label += "Alt+";
    }
    return Label.append(KeyLabel(Chord.Key));
}

std::optional<KeyChord> ParseKeyChord(std::string_view Label) {
    KeyChord Chord;
    const auto TakeModifier = [&Label](std::string_view Prefix) {
        const bool Found = Label.starts_with(Prefix);
        if (Found) {
            Label.remove_prefix(Prefix.size());
        }
        return Found;
    };
    Chord.Ctrl = TakeModifier("Ctrl+");
    Chord.Shift = TakeModifier("Shift+");
    Chord.Alt = TakeModifier("Alt+");
    for (const platform::KeyCode Key : core::EnumValues<platform::KeyCode>) {
        if (IsShortcutKey(Key) && KeyLabel(Key) == Label) {
            Chord.Key = Key;
            return Chord;
        }
    }
    return std::nullopt;
}

std::optional<KeyChord> FindPressedChord(const platform::InputFrame& Input) {
    for (const platform::KeyCode Key : core::EnumValues<platform::KeyCode>) {
        if (IsShortcutKey(Key) && Input.WasKeyPressed(Key)) {
            const HeldModifiers Held = FindModifiers(KeysAtPress(Input));
            return KeyChord{
                .Key = platform::ReadKeyLabel(Key),
                .Ctrl = Held.Ctrl,
                .Shift = Held.Shift,
                .Alt = Held.Alt
            };
        }
    }
    return std::nullopt;
}

bool IsPlainChord(KeyChord Chord) {
    const bool FunctionKey = Chord.Key >= platform::KeyCode::F1 && Chord.Key <= platform::KeyCode::F12;
    return !Chord.Ctrl && !Chord.Alt && !FunctionKey && Chord.Key != platform::KeyCode::Pause;
}

bool IsTextFieldChord(KeyChord Chord, bool HoldsText, bool HasUndoneTyping) {
    using platform::KeyCode;
    if (IsPlainChord(Chord)) {
        return true;
    }
    if (!Chord.Ctrl || Chord.Alt) {
        return false;
    }
    if (Chord.Key == KeyCode::KeyY || Chord.Key == KeyCode::KeyZ) {
        return HoldsText || (HasUndoneTyping && (Chord.Key == KeyCode::KeyY || Chord.Shift));
    }
    constexpr std::array EditingKeys = {
        KeyCode::KeyA,
        KeyCode::KeyC,
        KeyCode::KeyV,
        KeyCode::KeyX,
        KeyCode::Left,
        KeyCode::Right,
        KeyCode::Up,
        KeyCode::Down,
        KeyCode::Home,
        KeyCode::End,
        KeyCode::Backspace,
        KeyCode::Delete,
    };
    return std::ranges::contains(EditingKeys, Chord.Key);
}

bool IsChordHeld(const platform::InputFrame& Input, KeyChord Chord) {
    return ContainsLabel(Input.KeysDown, Chord.Key) && ModifiersMatch(Input.KeysDown, Chord);
}

bool WasChordPressed(const platform::InputFrame& Input, KeyChord Chord) {
    return ContainsLabel(Input.KeysPressed, Chord.Key) && ModifiersMatch(KeysAtPress(Input), Chord);
}

bool WasUnusableKeyPressed(const platform::InputFrame& Input) {
    using platform::KeyCode;
    return Input.WasKeyPressed(KeyCode::CapsLock) ||
        std::ranges::any_of(core::EnumValues<KeyCode>, [&Input](KeyCode Key) {
               return Key >= KeyCode::GamepadSouth && Key <= KeyCode::GamepadDpadRight && Input.WasKeyPressed(Key);
           });
}

bool ChordRepeat::Fires(const platform::InputFrame& Input, KeyChord Chord, f64 DeltaSec) {
    constexpr f64 DelaySec = 0.275;
    constexpr f64 IntervalSec = 0.05;
    if (WasChordPressed(Input, Chord)) {
        HeldSec = 0.0;
        Pressed = Chord;
        return true;
    }
    // A chord that got this meaning while it was already down does not repeat.
    if (!IsChordHeld(Input, Chord) || Pressed != Chord) {
        HeldSec = 0.0;
        Pressed = KeyChord{};
        return false;
    }
    const auto Repeats = [](f64 Sec) {
        return Sec < DelaySec ? -1.0 : std::floor((Sec - DelaySec) / IntervalSec);
    };
    const f64 Before = Repeats(HeldSec);
    HeldSec += DeltaSec;
    return Repeats(HeldSec) > Before;
}

std::string_view ExplainRefusedChord(const EditorShortcut& Shortcut, KeyChord Chord) {
    if (!Chord.IsBound()) {
        return Shortcut.Required ? "editor.preferences.key_required" : "";
    }
    if (Chord == KeyChord{.Key = platform::KeyCode::Escape}) {
        return "editor.preferences.key_escape";
    }
    if (Shortcut.InDialog && IsPlainChord(Chord)) {
        return "editor.preferences.key_typing";
    }
    if (Shortcut.WhileGameHasInput && !Chord.Ctrl && !Chord.Shift && !Chord.Alt) {
        return "editor.preferences.key_in_game";
    }
    return {};
}

std::string DescribeActionKeys(
    const platform::InputBindingsParams& Inputs,
    core::StringId ContextName,
    core::StringId Action
) {
    // The first key of each binding, the one a keyboard player presses; the recording calls the move vector "move",
    // whose keys are the context's move binding.
    if (Action == "move"_id) {
        const platform::InputContextBindings* Active = Inputs.FindContext(ContextName);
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
    const std::vector<platform::KeyCode> Keys = Inputs.ListActionKeys(ContextName, Action);
    return Keys.empty() ? std::string() : std::string(core::EnumName(Keys.front()));
}

}  // namespace plana::editor
