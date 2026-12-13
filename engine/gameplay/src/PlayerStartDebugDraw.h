#pragma once

#include "plana/gameplay/PlayerSpawn.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::gameplay {

// What gameplay.player_start_debug_draw reads: the starts and where they stand.
using PlayerStartDebugDrawWorld = world::SystemWorld<
    world::Reads<world::DebugDrawParams, world::FrameTime, PlayerStartComponent, world::TransformComponent>,
    world::Writes<world::DebugDrawBuffer>>;

// gameplay.player_start_debug_draw (Extract), with world::DebugDrawParams::PlayerStarts on and until the scene first
// plays (world::FrameTime::SceneStarted): each PlayerStart as the capsule a character starting there fills (a
// CharacterController's default size), standing on the start's position, and an arrow from its front toward its facing.
void EmitPlayerStartDebugDraw(PlayerStartDebugDrawWorld& World);

}  // namespace plana::gameplay
