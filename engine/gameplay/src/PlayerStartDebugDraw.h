#pragma once

#include "plana/gameplay/PlayerSpawn.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"

namespace plana::gameplay {

// What gameplay.player_start_debug_draw reads: the starts, where they stand and the character tuning.
using PlayerStartDebugDrawWorld = world::SystemWorld<
    world::Reads<world::DebugDrawParams, physics::PhysicsWorld, PlayerStartComponent, world::TransformComponent>,
    world::Writes<world::DebugDrawBuffer>>;

// gameplay.player_start_debug_draw (Extract), with world::DebugDrawParams::PlayerStarts on: each PlayerStart as the
// capsule a character starting there fills (the character tuning's default profile), standing on the start's
// position, and an arrow from its middle toward its facing.
void EmitPlayerStartDebugDraw(PlayerStartDebugDrawWorld& World);

}  // namespace plana::gameplay
