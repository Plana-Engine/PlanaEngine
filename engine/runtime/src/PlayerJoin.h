#pragma once

#include "plana/core/Types.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

world::EntityId JoinPlayer(world::World& TargetWorld, u32 Slot);
// The entity the player steered stays; it is the game's.
void RemovePlayer(world::World& TargetWorld, u32 Slot);

world::EntityId RestorePlayer(world::World& TargetWorld, u32 Slot, world::EntityRef Controlled);

}  // namespace plana::runtime
