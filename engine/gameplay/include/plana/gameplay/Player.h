#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include "plana/core/Assert.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::world {
class World;
}

namespace plana::gameplay {

// How many players one game can have at once (Stage 4 co-op plays four).
inline constexpr u32 MaxPlayerSlots = 4;

// One person playing: their input slot and the entity they steer now. The player outlives what it controls: when the
// character dies, respawns or is swapped, game code points Controlled at the new one, and the player's input, camera
// and game-wide progress stay with the player. Slot 0 is this machine's keyboard, mouse and pad; the other slots get
// their input from Runtime::SubmitPlayerInput (another pad, the network, an agent). A game reads a player's input with
// PlayerInputs::ForPlayer(Player). Runtime only: no scene holds a Player; the engine makes one when the player joins
// (plana/gameplay/PlayerSpawn.h).
struct PlayerComponent {
    u32 Slot = 0;
    // The entity the player steers. "Controls nothing" has one meaning: Resolve(Controlled) is invalid, whether the ref
    // is unset or names a despawned entity (dead and waiting, in a menu, spectating). Readers always go through
    // Resolve; none checks IsSet() on its own.
    world::EntityRef Controlled{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// This tick's named actions and axes of every player slot (no raw keys; ARCHITECTURE.md 3.5), set by the runtime
// before each tick. A slot nobody plays reads as all released.
struct PlayerInputs {
    // Name when declared as a World resource in a system's Reads (world::Access).
    static constexpr std::string_view ResourceName = "PlayerInputs";

    std::array<platform::ResolvedInputActions, MaxPlayerSlots> Slots{};

    // The input of Player's slot this tick. A game system declares PlayerInputs and PlayerComponent in Reads<> and gets
    // the player steering a character with FindControllingPlayer (below), or goes over every player.
    [[nodiscard]] const platform::ResolvedInputActions& ForPlayer(const PlayerComponent& Player) const noexcept {
        PLANA_VERIFY(Player.Slot < MaxPlayerSlots, "Player.Slot is below MaxPlayerSlots");
        return Slots[std::min(Player.Slot, MaxPlayerSlots - 1)];
    }
};

// Player and PlayerStart (plana/gameplay/PlayerSpawn.h).
void RegisterPlayerComponents(world::World& TargetWorld);

// The player (PlayerComponent) whose Controlled is Entity; an invalid id when no player steers it. With two players
// on one entity (a mistake the Inspector shows), the first in entity order. SourceWorld is a World or a system view
// that reads PlayerComponent.
template <typename SourceType>
[[nodiscard]] world::EntityId FindControllingPlayer(const SourceType& SourceWorld, world::EntityId Entity) {
    world::EntityId Found{};
    if (!Entity.IsValid()) {
        return Found;
    }
    SourceWorld.template Each<PlayerComponent>([&](world::EntityId PlayerEntity, const PlayerComponent& Player) {
        if (!Found.IsValid() && SourceWorld.Resolve(Player.Controlled) == Entity) {
            Found = PlayerEntity;
        }
    });
    return Found;
}

// The Player of Slot; an invalid id while that slot has not joined. SourceWorld is a World or a system view that
// reads PlayerComponent.
template <typename SourceType>
[[nodiscard]] world::EntityId FindPlayerOfSlot(const SourceType& SourceWorld, u32 Slot) {
    world::EntityId Found{};
    SourceWorld.template Each<PlayerComponent>([&](world::EntityId PlayerEntity, const PlayerComponent& Player) {
        if (!Found.IsValid() && Player.Slot == Slot) {
            Found = PlayerEntity;
        }
    });
    return Found;
}

}  // namespace plana::gameplay
