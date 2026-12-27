#pragma once

#include <array>
#include <optional>
#include <span>

#include "plana/core/PersonId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/world/Entity.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

using LocalPersonList = std::array<core::PersonId, gameplay::MaxPlayerSlots>;

inline constexpr core::PersonId DefaultPerson{core::Uuid{0x9A0C5F2E7B1D4C38ULL, 0x8E61D3A4F05B2C97ULL}};

// Who sits at each input slot of this machine: Owner at the first one, their guests at the others.
[[nodiscard]] LocalPersonList ListLocalPersons(const core::PersonId& Owner);

struct JoiningPlayer {
    core::PersonId Person;
    std::optional<u32> Slot;  // unset: plays on another machine
};

// Someone who played before gets back what they steered.
world::EntityId JoinPlayer(world::World& TargetWorld, const JoiningPlayer& Joining);
// The Player stays for when they come back, and what they steered too.
void DisconnectPlayer(world::World& TargetWorld, const core::PersonId& Person);
// The entity the player steered stays; it is the game's.
void RemovePlayer(world::World& TargetWorld, u32 Slot);

[[nodiscard]] world::EntityId FindPlayer(const world::World& TargetWorld, const core::PersonId& Person);

// The players of a save, not connected until they join. A person at this machine whom the save does not know takes over
// the player saved at their slot: the save came from another machine or is older than person ids.
void RestorePlayers(
    world::World& TargetWorld,
    std::span<const gameplay::SaveGameContents::Player> Saved,
    const LocalPersonList& LocalPersons
);

}  // namespace plana::runtime
