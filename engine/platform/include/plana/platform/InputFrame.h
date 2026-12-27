#pragma once

#include <array>
#include <bitset>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::platform {

enum class KeyCode : u8 {
    KeyA = 0,
    KeyB = 1,
    KeyC = 2,
    KeyD = 3,
    KeyE = 4,
    KeyF = 5,
    KeyG = 6,
    KeyH = 7,
    KeyI = 8,
    KeyJ = 9,
    KeyK = 10,
    KeyL = 11,
    KeyM = 12,
    KeyN = 13,
    KeyO = 14,
    KeyP = 15,
    KeyQ = 16,
    KeyR = 17,
    KeyS = 18,
    KeyT = 19,
    KeyU = 20,
    KeyV = 21,
    KeyW = 22,
    KeyX = 23,
    KeyY = 24,
    KeyZ = 25,

    Digit0 = 26,
    Digit1 = 27,
    Digit2 = 28,
    Digit3 = 29,
    Digit4 = 30,
    Digit5 = 31,
    Digit6 = 32,
    Digit7 = 33,
    Digit8 = 34,
    Digit9 = 35,

    F1 = 36,
    F2 = 37,
    F3 = 38,
    F4 = 39,
    F5 = 40,
    F6 = 41,
    F7 = 42,
    F8 = 43,
    F9 = 44,
    F10 = 45,
    F11 = 46,
    F12 = 47,

    Space = 48,
    Enter = 49,
    Escape = 50,
    Backspace = 51,
    Tab = 52,
    LeftShift = 53,
    RightShift = 54,
    LeftControl = 55,
    RightControl = 56,
    LeftAlt = 57,
    RightAlt = 58,
    Up = 59,
    Down = 60,
    Left = 61,
    Right = 62,
    Home = 63,
    End = 64,
    PageUp = 65,
    PageDown = 66,
    Insert = 67,
    Delete = 68,
    CapsLock = 69,

    Minus = 70,
    Equals = 71,
    LeftBracket = 72,
    RightBracket = 73,
    Backslash = 74,
    Semicolon = 75,
    Apostrophe = 76,
    Grave = 77,
    Comma = 78,
    Period = 79,
    Slash = 80,

    MouseLeft = 81,
    MouseRight = 82,
    MouseMiddle = 83,
    MouseX1 = 84,
    MouseX2 = 85,

    GamepadSouth = 86,
    GamepadEast = 87,
    GamepadWest = 88,
    GamepadNorth = 89,
    GamepadLeftShoulder = 90,
    GamepadRightShoulder = 91,
    GamepadLeftStick = 92,
    GamepadRightStick = 93,
    GamepadStart = 94,
    GamepadBack = 95,
    GamepadLeftTrigger = 96,
    GamepadRightTrigger = 97,
    // The left stick as four keys, one held at a time, so a push moves a menu by one step.
    GamepadLeftStickUp = 98,
    GamepadLeftStickDown = 99,
    GamepadLeftStickLeft = 100,
    GamepadLeftStickRight = 101,
    GamepadDpadUp = 102,
    GamepadDpadDown = 103,
    GamepadDpadLeft = 104,
    GamepadDpadRight = 105,

    Numpad0 = 106,
    Numpad1 = 107,
    Numpad2 = 108,
    Numpad3 = 109,
    Numpad4 = 110,
    Numpad5 = 111,
    Numpad6 = 112,
    Numpad7 = 113,
    Numpad8 = 114,
    Numpad9 = 115,
    NumpadAdd = 116,
    NumpadSubtract = 117,
    NumpadMultiply = 118,
    NumpadDivide = 119,
    NumpadDecimal = 120,

    Pause = 121,

    Count = 122,
};

class KeySet {
public:
    [[nodiscard]] constexpr bool Contains(KeyCode Key) const noexcept {
        return Key < KeyCode::Count && Keys[static_cast<usize>(Key)];
    }

    constexpr void Add(KeyCode Key) noexcept {
        if (Key < KeyCode::Count) {
            Keys[static_cast<usize>(Key)] = true;
        }
    }

    constexpr void Remove(KeyCode Key) noexcept {
        if (Key < KeyCode::Count) {
            Keys[static_cast<usize>(Key)] = false;
        }
    }

    constexpr void AddAll(const KeySet& Other) noexcept {
        Keys |= Other.Keys;
    }

    [[nodiscard]] constexpr KeySet Without(const KeySet& Other) const noexcept {
        KeySet Rest = *this;
        Rest.Keys &= ~Other.Keys;
        return Rest;
    }

private:
    std::bitset<static_cast<usize>(KeyCode::Count)> Keys;
};

// People who can play on one machine, each with their own gamepad.
inline constexpr u32 MaxLocalPlayers = 4;

struct GamepadFrame {
    bool Connected = false;
    KeySet KeysDown;
    KeySet KeysPressed;
    KeySet KeysReleased;
    core::Vec2 RawLeftStick{0.0f, 0.0f};
    core::Vec2 RawRightStick{0.0f, 0.0f};
    f32 RawLeftTrigger = 0.0f;
    f32 RawRightTrigger = 0.0f;

    constexpr void AddKeyDownChanges(const KeySet& PreviousKeysDown) noexcept {
        KeysPressed.AddAll(KeysDown.Without(PreviousKeysDown));
        KeysReleased.AddAll(PreviousKeysDown.Without(KeysDown));
    }

    constexpr void ClearKeyTransitions() noexcept {
        KeysPressed = {};
        KeysReleased = {};
    }

    constexpr void AddKeyTransitions(const GamepadFrame& Other) noexcept {
        KeysPressed.AddAll(Other.KeysPressed);
        KeysReleased.AddAll(Other.KeysReleased);
    }
};

// A key that edits text, or without one the text typed.
struct TextEdit {
    KeyCode Key = KeyCode::Count;
    bool Shift = false;
    bool Control = false;
    bool Alt = false;
    std::string Typed;
};

struct TextInputFrame {
    std::string Composition;
    // In the order they came.
    std::vector<TextEdit> Edits;

    void Type(std::string_view Typed) {
        if (Edits.empty() || Edits.back().Key != KeyCode::Count) {
            Edits.emplace_back();
        }
        Edits.back().Typed += Typed;
    }
};

[[nodiscard]] constexpr bool IsModifierKey(KeyCode Key) noexcept {
    return Key >= KeyCode::LeftShift && Key <= KeyCode::RightAlt;
}

struct InputFrame {
    u64 Tick = 0;
    f32 DeltaSec = 0.0f;

    core::Vec2 LookDelta{0.0f, 0.0f};
    // In window points; empty while the pointer is outside the window.
    std::optional<core::Vec2> PointerPosition;
    f32 ScrollDelta = 0.0f;

    // Only an agent or a test sets these; a device fills the raw values below.
    core::Vec2 InjectedMove{0.0f, 0.0f};
    f32 InjectedLeftTrigger = 0.0f;
    f32 InjectedRightTrigger = 0.0f;

    core::Vec2 RawLeftStick{0.0f, 0.0f};
    core::Vec2 RawRightStick{0.0f, 0.0f};
    f32 RawLeftTrigger = 0.0f;
    f32 RawRightTrigger = 0.0f;
    bool HasGamepadAnalog = false;
    bool LastGamepadUnplugged = false;
    bool WindowFocused = true;

    KeySet KeysDown;
    KeySet KeysPressed;
    KeySet KeysReleased;
    // What was down when the last key of this frame that is no modifier was pressed: a quick Ctrl+S goes down and up
    // within one slow frame.
    std::optional<KeySet> KeysDownAtPress;

    // Each local player's own gamepad, while more than one person plays (Platform::SetLocalPlayerCount). Everything
    // above is what all devices do together: menus and a single player take any of them.
    std::array<GamepadFrame, MaxLocalPlayers> PlayerGamepads{};

    bool QuitRequested = false;
    // The window lost the focus, so every key came up without the person letting go of it.
    bool FocusLost = false;
    bool Injected = false;
    // Typing an injected frame brings for the game's own UI. A person's typing comes from Platform::TakeTextInput,
    // which the Editor reads first, so text sent to the game never lands in an Editor field.
    TextInputFrame Text;
    // Made for the game alone (Platform::InjectGameInput): the pointer is on the game's picture, not in the window.
    bool ForGame = false;

    [[nodiscard]] constexpr bool IsKeyDown(KeyCode Key) const noexcept {
        return KeysDown.Contains(Key);
    }

    [[nodiscard]] constexpr bool WasKeyPressed(KeyCode Key) const noexcept {
        return KeysPressed.Contains(Key);
    }

    [[nodiscard]] constexpr bool WasKeyReleased(KeyCode Key) const noexcept {
        return KeysReleased.Contains(Key);
    }

    constexpr void AddKeyDownChanges(const KeySet& PreviousKeysDown) noexcept {
        KeysPressed.AddAll(KeysDown.Without(PreviousKeysDown));
        KeysReleased.AddAll(PreviousKeysDown.Without(KeysDown));
    }

    constexpr void RecordKeyEvent(KeyCode Key, bool Down) noexcept {
        (Down ? KeysPressed : KeysReleased).Add(Key);
    }

    constexpr void SetKeyDown(KeyCode Key, bool Down) noexcept {
        if (Down) {
            KeysDown.Add(Key);
        } else {
            KeysDown.Remove(Key);
        }
    }

    constexpr void ConsumeKeyPress(KeyCode Key) noexcept {
        KeysPressed.Remove(Key);
        for (GamepadFrame& Gamepad : PlayerGamepads) {
            Gamepad.KeysPressed.Remove(Key);
        }
    }

    constexpr void HideHeldKeys(const KeySet& Keys) noexcept {
        KeysDown = KeysDown.Without(Keys);
        KeysReleased = KeysReleased.Without(Keys);
        for (GamepadFrame& Gamepad : PlayerGamepads) {
            Gamepad.KeysDown = Gamepad.KeysDown.Without(Keys);
            Gamepad.KeysReleased = Gamepad.KeysReleased.Without(Keys);
        }
    }

    constexpr void ClearKeyTransitions() noexcept {
        KeysPressed = {};
        KeysReleased = {};
        for (GamepadFrame& Gamepad : PlayerGamepads) {
            Gamepad.ClearKeyTransitions();
        }
    }

    constexpr void AddKeyTransitions(const InputFrame& Other) noexcept {
        KeysPressed.AddAll(Other.KeysPressed);
        KeysReleased.AddAll(Other.KeysReleased);
        for (usize Player = 0; Player < PlayerGamepads.size(); ++Player) {
            PlayerGamepads[Player].AddKeyTransitions(Other.PlayerGamepads[Player]);
        }
    }

    // What one of several local players does: their own gamepad, and for player 0 the keyboard and mouse too.
    [[nodiscard]] InputFrame ForLocalPlayer(u32 Player) const noexcept;

    constexpr void ClearControls() noexcept {
        InjectedMove = core::Vec2{0.0f, 0.0f};
        LookDelta = core::Vec2{0.0f, 0.0f};
        ScrollDelta = 0.0f;
        InjectedLeftTrigger = 0.0f;
        InjectedRightTrigger = 0.0f;
        RawLeftStick = core::Vec2{0.0f, 0.0f};
        RawRightStick = core::Vec2{0.0f, 0.0f};
        RawLeftTrigger = 0.0f;
        RawRightTrigger = 0.0f;
        HasGamepadAnalog = false;
        KeysDown = {};
        ClearKeyTransitions();
        PlayerGamepads = {};
    }
};

}  // namespace plana::platform
