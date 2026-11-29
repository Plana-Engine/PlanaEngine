#pragma once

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
};

[[nodiscard]] constexpr u64 ButtonBit(InputButton Button) noexcept {
    return 1ULL << static_cast<u8>(Button);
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
};

}  // namespace plana::platform
