#pragma once

#include <array>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::platform {

// Physical keyboard, mouse and gamepad buttons. The only kind of button input there is: every game meaning
// (jump, sprint, move) comes from binding KeyCodes to named actions, axes and the move vector in InputActionMap
// (content/config/input_bindings.json).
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

// Key names (bindings, agent inputs) are the enumerator names: core::EnumName / core::EnumFromName<KeyCode>.

// Tick-level deterministic input snapshot consumed by gameplay, replay, AI agents, and netcode.
struct InputFrame {
    u64 Tick = 0;
    f32 DeltaSec = 0.0f;

    // Unshaped analog move input in [-1, 1] (agents, tests, replay), read with the left stick by the move vector of
    // the active input context. Keys reach the move vector through that context's "move" bindings.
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

    // Physical KeyCode bitsets (keyboard, mouse, gamepad).
    std::array<u64, KeyBitWordCount> KeysDownMask{};
    std::array<u64, KeyBitWordCount> KeysPressedMask{};
    std::array<u64, KeyBitWordCount> KeysReleasedMask{};

    bool QuitRequested = false;
    // Queued by Platform::InjectInput (AI agent, tests, scripted input) instead of read from the OS. Injected input
    // always reaches the game: DevTools viewport focus only gates what the person types and clicks.
    bool Injected = false;

    [[nodiscard]] constexpr bool IsKeyDown(KeyCode Key) const noexcept {
        return HasKeyBit(KeysDownMask, Key);
    }

    [[nodiscard]] constexpr bool WasKeyPressed(KeyCode Key) const noexcept {
        return HasKeyBit(KeysPressedMask, Key);
    }

    [[nodiscard]] constexpr bool WasKeyReleased(KeyCode Key) const noexcept {
        return HasKeyBit(KeysReleasedMask, Key);
    }

    // Adds the keys that went down or up since PreviousKeysDownMask to this frame's transitions. Presses and releases
    // already recorded (RecordKeyEvent, or set on an injected frame) stay: a key pressed and released between two
    // polls is down in neither mask yet still shows its press and its release.
    constexpr void AddKeyDownChanges(const std::array<u64, KeyBitWordCount>& PreviousKeysDownMask) noexcept {
        for (usize Word = 0; Word < KeyBitWordCount; ++Word) {
            KeysPressedMask[Word] |= KeysDownMask[Word] & ~PreviousKeysDownMask[Word];
            KeysReleasedMask[Word] |= ~KeysDownMask[Word] & PreviousKeysDownMask[Word];
        }
    }

    // Records one key or button event read from the OS (key repeats are not presses): the press or release shows in
    // this frame even when the key is back where it was by the end of the poll.
    constexpr void RecordKeyEvent(KeyCode Key, bool Down) noexcept {
        SetKeyBit(Down ? KeysPressedMask : KeysReleasedMask, Key, true);
    }

    constexpr void SetKeyDown(KeyCode Key, bool Down) noexcept {
        SetKeyBit(KeysDownMask, Key, Down);
    }

    // Drops this frame's press of Key, so a press the engine already handled (the click that locks the mouse) does
    // not also reach gameplay.
    constexpr void ConsumeKeyPress(KeyCode Key) noexcept {
        SetKeyBit(KeysPressedMask, Key, false);
    }

    // Drops this frame's pressed and released transitions; which keys are down stays.
    constexpr void ClearKeyTransitions() noexcept {
        KeysPressedMask = {};
        KeysReleasedMask = {};
    }

    // Adds Other's pressed and released transitions to this frame's (presses latched across rendered frames).
    constexpr void AddKeyTransitions(const InputFrame& Other) noexcept {
        for (usize Word = 0; Word < KeyBitWordCount; ++Word) {
            KeysPressedMask[Word] |= Other.KeysPressedMask[Word];
            KeysReleasedMask[Word] |= Other.KeysReleasedMask[Word];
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
        KeysDownMask = {};
        ClearKeyTransitions();
    }

private:
    [[nodiscard]] static constexpr bool HasKeyBit(const std::array<u64, KeyBitWordCount>& Mask, KeyCode Key) noexcept {
        const auto BitIndex = static_cast<usize>(Key);
        if (BitIndex >= static_cast<usize>(KeyCode::Count)) {
            return false;
        }
        return (Mask[BitIndex / 64u] & (1ULL << (BitIndex % 64u))) != 0;
    }

    static constexpr void SetKeyBit(std::array<u64, KeyBitWordCount>& Mask, KeyCode Key, bool Set) noexcept {
        const auto BitIndex = static_cast<usize>(Key);
        if (BitIndex >= static_cast<usize>(KeyCode::Count)) {
            return;
        }
        const u64 Bit = 1ULL << (BitIndex % 64u);
        if (Set) {
            Mask[BitIndex / 64u] |= Bit;
        } else {
            Mask[BitIndex / 64u] &= ~Bit;
        }
    }
};

}  // namespace plana::platform
