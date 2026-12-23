#include "plana/platform/GamepadSeats.h"

#include <algorithm>

#include "plana/core/Assert.h"

namespace plana::platform {

void GamepadSeats::SetPlayers(u32 Count) {
    PLANA_VERIFY(Count >= 1u && Count <= MaxLocalPlayers, "{} local players: 1 to {}", Count, MaxLocalPlayers);
    const u32 Players = std::clamp(Count, 1u, MaxLocalPlayers);
    if (Players == PlayerCount) {
        return;
    }
    PlayerCount = Players;
    GamepadOfPlayer = {};
    const u32 Seated = std::min(PlayerCount, static_cast<u32>(Connected.size()));
    for (u32 Index = 0; Index < Seated; ++Index) {
        GamepadOfPlayer[PlayerCount - Seated + Index] = Connected[Index];
    }
}

void GamepadSeats::Connect(u32 Gamepad) {
    if (std::ranges::contains(Connected, Gamepad)) {
        return;
    }
    Connected.push_back(Gamepad);
    for (u32 Player = PlayerCount; Player > 0u; --Player) {
        if (!GamepadOfPlayer[Player - 1u].has_value()) {
            GamepadOfPlayer[Player - 1u] = Gamepad;
            return;
        }
    }
}

void GamepadSeats::Disconnect(u32 Gamepad) {
    std::erase(Connected, Gamepad);
    const std::optional<u32> Player = FindPlayer(Gamepad);
    if (!Player.has_value()) {
        return;
    }
    const auto Spare = std::ranges::find_if(Connected, [this](u32 Other) {
        return !FindPlayer(Other).has_value();
    });
    GamepadOfPlayer[*Player] = Spare != Connected.end() ? std::optional(*Spare) : std::nullopt;
}

std::optional<u32> GamepadSeats::FindPlayer(u32 Gamepad) const {
    const auto Found = std::ranges::find(GamepadOfPlayer, std::optional(Gamepad));
    return Found != GamepadOfPlayer.end() ? std::optional(static_cast<u32>(Found - GamepadOfPlayer.begin()))
                                          : std::nullopt;
}

}  // namespace plana::platform
