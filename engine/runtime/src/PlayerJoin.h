#pragma once

#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

// Joins the player of Slot: makes its Player entity (named PlayerSlot<Slot>, with a Uuid that the slot names, so
// every run and replay makes the same one; marked spawned at runtime), controlling nothing yet, and lists it in
// gameplay::JoinedPlayers for the game's AddOnPlayerJoined systems. A slot that already has a Player is not joined
// again. Only the runtime joins players (slot 0 whenever a scene finishes loading); games never do.
world::EntityId JoinPlayer(world::World& TargetWorld, u32 Slot);

// Makes the Player of Slot as JoinPlayer does, already steering Controlled and without joining: the game's
// AddOnPlayerJoined systems do not run for it (a save game load, plana/gameplay/SaveGame.h). A slot that already has a
// Player only gets Controlled.
world::EntityId RestorePlayer(world::World& TargetWorld, u32 Slot, world::EntityRef Controlled);

}  // namespace plana::runtime
