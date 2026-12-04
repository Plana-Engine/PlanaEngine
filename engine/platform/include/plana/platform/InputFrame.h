#pragma once

#include <array>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::platform {

enum class InputButton : u8 {
    MoveForward = 0,
    MoveBackward = 1,
    MoveLeft = 2,
    MoveRight = 3,
    Jump = 4,
    Sprint = 5,
    Crouch = 6,
    Interact = 7,
    PrimaryAction = 8,
    SecondaryAction = 9,
    AuxiliaryAction1 = 10,
    Pause = 11,
    AuxiliaryAction2 = 12,
    CameraToggle = 13,
    AuxiliaryAction3 = 14,
    AuxiliaryAction4 = 15,
    UiConfirm = 16,
    UiCancel = 17,
    UiNavigationUp = 18,
    UiNavigationDown = 19,
    UiNavigationLeft = 20,
    UiNavigationRight = 21,
    Count = 22,
};

[[nodiscard]] constexpr u64 ButtonBit(InputButton Button) noexcept {
    return 1ULL << static_cast<u8>(Button);
}

[[nodiscard]] constexpr const char* InputButtonToString(InputButton Button) noexcept {
    switch (Button) {
        case InputButton::MoveForward:
            return "MoveForward";
        case InputButton::MoveBackward:
            return "MoveBackward";
        case InputButton::MoveLeft:
            return "MoveLeft";
        case InputButton::MoveRight:
            return "MoveRight";
        case InputButton::Jump:
            return "Jump";
        case InputButton::Sprint:
            return "Sprint";
        case InputButton::Crouch:
            return "Crouch";
        case InputButton::Interact:
            return "Interact";
        case InputButton::PrimaryAction:
            return "PrimaryAction";
        case InputButton::SecondaryAction:
            return "SecondaryAction";
        case InputButton::AuxiliaryAction1:
            return "AuxiliaryAction1";
        case InputButton::Pause:
            return "Pause";
        case InputButton::AuxiliaryAction2:
            return "AuxiliaryAction2";
        case InputButton::CameraToggle:
            return "CameraToggle";
        case InputButton::AuxiliaryAction3:
            return "AuxiliaryAction3";
        case InputButton::AuxiliaryAction4:
            return "AuxiliaryAction4";
        case InputButton::UiConfirm:
            return "UiConfirm";
        case InputButton::UiCancel:
            return "UiCancel";
        case InputButton::UiNavigationUp:
            return "UiNavigationUp";
        case InputButton::UiNavigationDown:
            return "UiNavigationDown";
        case InputButton::UiNavigationLeft:
            return "UiNavigationLeft";
        case InputButton::UiNavigationRight:
            return "UiNavigationRight";
        case InputButton::Count:
        default:
            return "Unknown";
    }
}

[[nodiscard]] constexpr bool TryParseInputButton(std::string_view Name, InputButton& OutButton) noexcept {
    for (u8 Index = 0; Index < static_cast<u8>(InputButton::Count); ++Index) {
        const auto Candidate = static_cast<InputButton>(Index);
        if (Name == InputButtonToString(Candidate)) {
            OutButton = Candidate;
            return true;
        }
    }
    return false;
}

// Raw physical keyboard, mouse, and gamepad button codes independent of game semantics.
// Games bind arbitrary KeyCode values to named actions/axes in InputActionMap.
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
    GamepadDpadUp = 96,
    GamepadDpadDown = 97,
    GamepadDpadLeft = 98,
    GamepadDpadRight = 99,

    Numpad0 = 100,
    Numpad1 = 101,
    Numpad2 = 102,
    Numpad3 = 103,
    Numpad4 = 104,
    Numpad5 = 105,
    Numpad6 = 106,
    Numpad7 = 107,
    Numpad8 = 108,
    Numpad9 = 109,

    Count = 110,
};

inline constexpr usize KeyBitWordCount = 2;
static_assert(static_cast<usize>(KeyCode::Count) <= KeyBitWordCount * 64u);

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
[[nodiscard]] constexpr const char* KeyCodeToString(KeyCode Key) noexcept {
    switch (Key) {
        case KeyCode::KeyA:
            return "KeyA";
        case KeyCode::KeyB:
            return "KeyB";
        case KeyCode::KeyC:
            return "KeyC";
        case KeyCode::KeyD:
            return "KeyD";
        case KeyCode::KeyE:
            return "KeyE";
        case KeyCode::KeyF:
            return "KeyF";
        case KeyCode::KeyG:
            return "KeyG";
        case KeyCode::KeyH:
            return "KeyH";
        case KeyCode::KeyI:
            return "KeyI";
        case KeyCode::KeyJ:
            return "KeyJ";
        case KeyCode::KeyK:
            return "KeyK";
        case KeyCode::KeyL:
            return "KeyL";
        case KeyCode::KeyM:
            return "KeyM";
        case KeyCode::KeyN:
            return "KeyN";
        case KeyCode::KeyO:
            return "KeyO";
        case KeyCode::KeyP:
            return "KeyP";
        case KeyCode::KeyQ:
            return "KeyQ";
        case KeyCode::KeyR:
            return "KeyR";
        case KeyCode::KeyS:
            return "KeyS";
        case KeyCode::KeyT:
            return "KeyT";
        case KeyCode::KeyU:
            return "KeyU";
        case KeyCode::KeyV:
            return "KeyV";
        case KeyCode::KeyW:
            return "KeyW";
        case KeyCode::KeyX:
            return "KeyX";
        case KeyCode::KeyY:
            return "KeyY";
        case KeyCode::KeyZ:
            return "KeyZ";
        case KeyCode::Digit0:
            return "Digit0";
        case KeyCode::Digit1:
            return "Digit1";
        case KeyCode::Digit2:
            return "Digit2";
        case KeyCode::Digit3:
            return "Digit3";
        case KeyCode::Digit4:
            return "Digit4";
        case KeyCode::Digit5:
            return "Digit5";
        case KeyCode::Digit6:
            return "Digit6";
        case KeyCode::Digit7:
            return "Digit7";
        case KeyCode::Digit8:
            return "Digit8";
        case KeyCode::Digit9:
            return "Digit9";
        case KeyCode::F1:
            return "F1";
        case KeyCode::F2:
            return "F2";
        case KeyCode::F3:
            return "F3";
        case KeyCode::F4:
            return "F4";
        case KeyCode::F5:
            return "F5";
        case KeyCode::F6:
            return "F6";
        case KeyCode::F7:
            return "F7";
        case KeyCode::F8:
            return "F8";
        case KeyCode::F9:
            return "F9";
        case KeyCode::F10:
            return "F10";
        case KeyCode::F11:
            return "F11";
        case KeyCode::F12:
            return "F12";
        case KeyCode::Space:
            return "Space";
        case KeyCode::Enter:
            return "Enter";
        case KeyCode::Escape:
            return "Escape";
        case KeyCode::Backspace:
            return "Backspace";
        case KeyCode::Tab:
            return "Tab";
        case KeyCode::LeftShift:
            return "LeftShift";
        case KeyCode::RightShift:
            return "RightShift";
        case KeyCode::LeftControl:
            return "LeftControl";
        case KeyCode::RightControl:
            return "RightControl";
        case KeyCode::LeftAlt:
            return "LeftAlt";
        case KeyCode::RightAlt:
            return "RightAlt";
        case KeyCode::Up:
            return "Up";
        case KeyCode::Down:
            return "Down";
        case KeyCode::Left:
            return "Left";
        case KeyCode::Right:
            return "Right";
        case KeyCode::Home:
            return "Home";
        case KeyCode::End:
            return "End";
        case KeyCode::PageUp:
            return "PageUp";
        case KeyCode::PageDown:
            return "PageDown";
        case KeyCode::Insert:
            return "Insert";
        case KeyCode::Delete:
            return "Delete";
        case KeyCode::CapsLock:
            return "CapsLock";
        case KeyCode::Minus:
            return "Minus";
        case KeyCode::Equals:
            return "Equals";
        case KeyCode::LeftBracket:
            return "LeftBracket";
        case KeyCode::RightBracket:
            return "RightBracket";
        case KeyCode::Backslash:
            return "Backslash";
        case KeyCode::Semicolon:
            return "Semicolon";
        case KeyCode::Apostrophe:
            return "Apostrophe";
        case KeyCode::Grave:
            return "Grave";
        case KeyCode::Comma:
            return "Comma";
        case KeyCode::Period:
            return "Period";
        case KeyCode::Slash:
            return "Slash";
        case KeyCode::MouseLeft:
            return "MouseLeft";
        case KeyCode::MouseRight:
            return "MouseRight";
        case KeyCode::MouseMiddle:
            return "MouseMiddle";
        case KeyCode::MouseX1:
            return "MouseX1";
        case KeyCode::MouseX2:
            return "MouseX2";
        case KeyCode::GamepadSouth:
            return "GamepadSouth";
        case KeyCode::GamepadEast:
            return "GamepadEast";
        case KeyCode::GamepadWest:
            return "GamepadWest";
        case KeyCode::GamepadNorth:
            return "GamepadNorth";
        case KeyCode::GamepadLeftShoulder:
            return "GamepadLeftShoulder";
        case KeyCode::GamepadRightShoulder:
            return "GamepadRightShoulder";
        case KeyCode::GamepadLeftStick:
            return "GamepadLeftStick";
        case KeyCode::GamepadRightStick:
            return "GamepadRightStick";
        case KeyCode::GamepadStart:
            return "GamepadStart";
        case KeyCode::GamepadBack:
            return "GamepadBack";
        case KeyCode::GamepadDpadUp:
            return "GamepadDpadUp";
        case KeyCode::GamepadDpadDown:
            return "GamepadDpadDown";
        case KeyCode::GamepadDpadLeft:
            return "GamepadDpadLeft";
        case KeyCode::GamepadDpadRight:
            return "GamepadDpadRight";
        case KeyCode::Numpad0:
            return "Numpad0";
        case KeyCode::Numpad1:
            return "Numpad1";
        case KeyCode::Numpad2:
            return "Numpad2";
        case KeyCode::Numpad3:
            return "Numpad3";
        case KeyCode::Numpad4:
            return "Numpad4";
        case KeyCode::Numpad5:
            return "Numpad5";
        case KeyCode::Numpad6:
            return "Numpad6";
        case KeyCode::Numpad7:
            return "Numpad7";
        case KeyCode::Numpad8:
            return "Numpad8";
        case KeyCode::Numpad9:
            return "Numpad9";
        case KeyCode::Count:
        default:
            return "Unknown";
    }
}

[[nodiscard]] constexpr bool TryParseKeyCode(std::string_view Name, KeyCode& OutKey) noexcept {
    for (u8 Index = 0; Index < static_cast<u8>(KeyCode::Count); ++Index) {
        const auto Candidate = static_cast<KeyCode>(Index);
        if (Name == KeyCodeToString(Candidate)) {
            OutKey = Candidate;
            return true;
        }
    }
    return false;
}

// Tick-level deterministic input snapshot consumed by gameplay, replay, AI agents, and netcode.
struct InputFrame {
    u64 Tick = 0;
    f32 DeltaSec = 0.0f;

    core::Vec2 MoveAxis{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};
    core::Vec2 PointerPosition{0.0f, 0.0f};
    f32 ScrollDelta = 0.0f;

    // Optional normalized analog trigger channels [0, 1] usable from keyboard/synthetic tests
    // without requiring HasGamepadAnalog deadzone shaping.
    f32 LeftTrigger = 0.0f;
    f32 RightTrigger = 0.0f;

    // Optional unshaped normalized gamepad analog channels (sticks in [-1, 1], triggers in [0, 1])
    // shaped deterministically by InputActionMap deadzone and response curves.
    core::Vec2 RawLeftStick{0.0f, 0.0f};
    core::Vec2 RawRightStick{0.0f, 0.0f};
    f32 RawLeftTrigger = 0.0f;
    f32 RawRightTrigger = 0.0f;
    bool HasGamepadAnalog = false;

    u64 DownMask = 0;
    u64 PressedMask = 0;
    u64 ReleasedMask = 0;

    // Raw physical KeyCode bitsets (keyboard, mouse, gamepad) for unrestricted game keybindings.
    std::array<u64, KeyBitWordCount> KeysDownMask{};
    std::array<u64, KeyBitWordCount> KeysPressedMask{};
    std::array<u64, KeyBitWordCount> KeysReleasedMask{};

    bool QuitRequested = false;

    [[nodiscard]] constexpr bool IsDown(InputButton Button) const noexcept {
        return (DownMask & ButtonBit(Button)) != 0;
    }

    [[nodiscard]] constexpr bool WasPressed(InputButton Button) const noexcept {
        return (PressedMask & ButtonBit(Button)) != 0;
    }

    [[nodiscard]] constexpr bool WasReleased(InputButton Button) const noexcept {
        return (ReleasedMask & ButtonBit(Button)) != 0;
    }

    [[nodiscard]] constexpr bool IsKeyDown(KeyCode Key) const noexcept {
        const auto BitIndex = static_cast<usize>(Key);
        if (BitIndex >= static_cast<usize>(KeyCode::Count)) {
            return false;
        }
        return (KeysDownMask[BitIndex / 64u] & (1ULL << (BitIndex % 64u))) != 0;
    }

    [[nodiscard]] constexpr bool WasKeyPressed(KeyCode Key) const noexcept {
        const auto BitIndex = static_cast<usize>(Key);
        if (BitIndex >= static_cast<usize>(KeyCode::Count)) {
            return false;
        }
        return (KeysPressedMask[BitIndex / 64u] & (1ULL << (BitIndex % 64u))) != 0;
    }

    [[nodiscard]] constexpr bool WasKeyReleased(KeyCode Key) const noexcept {
        const auto BitIndex = static_cast<usize>(Key);
        if (BitIndex >= static_cast<usize>(KeyCode::Count)) {
            return false;
        }
        return (KeysReleasedMask[BitIndex / 64u] & (1ULL << (BitIndex % 64u))) != 0;
    }

    constexpr void ComputeTransitions(u64 PreviousDownMask) noexcept {
        PressedMask = DownMask & ~PreviousDownMask;
        ReleasedMask = ~DownMask & PreviousDownMask;
    }

    constexpr void ComputeKeyTransitions(const std::array<u64, KeyBitWordCount>& PreviousKeysDownMask) noexcept {
        for (usize Word = 0; Word < KeyBitWordCount; ++Word) {
            KeysPressedMask[Word] = KeysDownMask[Word] & ~PreviousKeysDownMask[Word];
            KeysReleasedMask[Word] = ~KeysDownMask[Word] & PreviousKeysDownMask[Word];
        }
    }

    constexpr void SetButtonDown(InputButton Button, bool Down) noexcept {
        if (Down) {
            DownMask |= ButtonBit(Button);
        } else {
            DownMask &= ~ButtonBit(Button);
        }
    }

    constexpr void SetKeyDown(KeyCode Key, bool Down) noexcept {
        const auto BitIndex = static_cast<usize>(Key);
        if (BitIndex >= static_cast<usize>(KeyCode::Count)) {
            return;
        }
        const u64 Mask = 1ULL << (BitIndex % 64u);
        if (Down) {
            KeysDownMask[BitIndex / 64u] |= Mask;
        } else {
            KeysDownMask[BitIndex / 64u] &= ~Mask;
        }
    }

    constexpr void ClearControls() noexcept {
        MoveAxis = core::Vec2{0.0f, 0.0f};
        LookDelta = core::Vec2{0.0f, 0.0f};
        ScrollDelta = 0.0f;
        LeftTrigger = 0.0f;
        RightTrigger = 0.0f;
        RawLeftStick = core::Vec2{0.0f, 0.0f};
        RawRightStick = core::Vec2{0.0f, 0.0f};
        RawLeftTrigger = 0.0f;
        RawRightTrigger = 0.0f;
        HasGamepadAnalog = false;
        DownMask = 0;
        PressedMask = 0;
        ReleasedMask = 0;
        KeysDownMask = {};
        KeysPressedMask = {};
        KeysReleasedMask = {};
    }
};

}  // namespace plana::platform
