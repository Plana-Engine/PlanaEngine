#pragma once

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
    Handbrake = 10,
    Pause = 11,
    Horn = 12,
    CameraToggle = 13,
    ShiftUp = 14,
    ShiftDown = 15,
    UiConfirm = 16,
    UiCancel = 17,
    UiNavUp = 18,
    UiNavDown = 19,
    UiNavLeft = 20,
    UiNavRight = 21,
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
        case InputButton::Handbrake:
            return "Handbrake";
        case InputButton::Pause:
            return "Pause";
        case InputButton::Horn:
            return "Horn";
        case InputButton::CameraToggle:
            return "CameraToggle";
        case InputButton::ShiftUp:
            return "ShiftUp";
        case InputButton::ShiftDown:
            return "ShiftDown";
        case InputButton::UiConfirm:
            return "UiConfirm";
        case InputButton::UiCancel:
            return "UiCancel";
        case InputButton::UiNavUp:
            return "UiNavUp";
        case InputButton::UiNavDown:
            return "UiNavDown";
        case InputButton::UiNavLeft:
            return "UiNavLeft";
        case InputButton::UiNavRight:
            return "UiNavRight";
        case InputButton::Count:
        default:
            return "Unknown";
    }
}

[[nodiscard]] constexpr bool TryParseInputButton(std::string_view Name,
                                                 InputButton& OutButton) noexcept {
    for (u8 Index = 0; Index < static_cast<u8>(InputButton::Count); ++Index) {
        const auto Candidate = static_cast<InputButton>(Index);
        if (Name == InputButtonToString(Candidate)) {
            OutButton = Candidate;
            return true;
        }
    }
    return false;
}

// Tick-level deterministic input snapshot consumed by gameplay, replay, AI agents, and netcode.
struct InputFrame {
    u64 Tick = 0;
    f32 DeltaSeconds = 0.0f;

    core::Vec2 MoveAxis{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};
    core::Vec2 PointerPos{0.0f, 0.0f};
    f32 ScrollDelta = 0.0f;

    f32 Throttle = 0.0f;
    f32 Brake = 0.0f;
    f32 Steer = 0.0f;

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

    constexpr void ComputeTransitions(u64 PreviousDownMask) noexcept {
        PressedMask = DownMask & ~PreviousDownMask;
        ReleasedMask = ~DownMask & PreviousDownMask;
    }

    constexpr void SetButtonDown(InputButton Button, bool Down) noexcept {
        if (Down) {
            DownMask |= ButtonBit(Button);
        } else {
            DownMask &= ~ButtonBit(Button);
        }
    }

    constexpr void ClearControls() noexcept {
        MoveAxis = core::Vec2{0.0f, 0.0f};
        LookDelta = core::Vec2{0.0f, 0.0f};
        ScrollDelta = 0.0f;
        Throttle = 0.0f;
        Brake = 0.0f;
        Steer = 0.0f;
        RawLeftStick = core::Vec2{0.0f, 0.0f};
        RawRightStick = core::Vec2{0.0f, 0.0f};
        RawLeftTrigger = 0.0f;
        RawRightTrigger = 0.0f;
        HasGamepadAnalog = false;
        DownMask = 0;
        PressedMask = 0;
        ReleasedMask = 0;
    }
};

}  // namespace plana::platform
