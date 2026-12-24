#include "plana/platform/InputFrame.h"

#include "plana/core/EnumNames.h"
#include "plana/platform/InputPrompt.h"

namespace plana::platform {

InputFrame InputFrame::ForLocalPlayer(u32 Player) const noexcept {
    InputFrame Own = *this;
    Own.PlayerGamepads = {};
    if (Player == 0u) {
        // The keyboard and mouse stay; what the gamepads do together goes.
        for (const KeyCode Key : core::EnumValues<KeyCode>) {
            if (IsGamepadKey(Key)) {
                Own.KeysDown.Remove(Key);
                Own.KeysPressed.Remove(Key);
                Own.KeysReleased.Remove(Key);
            }
        }
    } else {
        Own.ClearControls();
    }
    const GamepadFrame Gamepad = Player < MaxLocalPlayers ? PlayerGamepads[Player] : GamepadFrame{};
    Own.KeysDown.AddAll(Gamepad.KeysDown);
    Own.KeysPressed.AddAll(Gamepad.KeysPressed);
    Own.KeysReleased.AddAll(Gamepad.KeysReleased);
    Own.HasGamepadAnalog = Gamepad.Connected;
    Own.RawLeftStick = Gamepad.RawLeftStick;
    Own.RawRightStick = Gamepad.RawRightStick;
    Own.RawLeftTrigger = Gamepad.RawLeftTrigger;
    Own.RawRightTrigger = Gamepad.RawRightTrigger;
    return Own;
}

}  // namespace plana::platform
