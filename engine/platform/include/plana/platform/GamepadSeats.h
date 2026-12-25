#pragma once

#include <array>
#include <optional>
#include <vector>

#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"

namespace plana::platform {

// Which local player holds which gamepad. A gamepad stays with its player until it is unplugged. With fewer gamepads
// than players the later players get them, because player 0 also has the keyboard.
class GamepadSeats {
public:
    void SetPlayers(u32 Count);
    void Connect(u32 Gamepad);
    void Disconnect(u32 Gamepad);

    [[nodiscard]] std::optional<u32> FindPlayer(u32 Gamepad) const;

private:
    u32 PlayerCount = 1;
    std::vector<u32> Connected;
    std::array<std::optional<u32>, MaxLocalPlayers> GamepadOfPlayer{};
};

}  // namespace plana::platform
