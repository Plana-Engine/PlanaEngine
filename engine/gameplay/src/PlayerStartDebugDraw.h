#pragma once

#include "plana/gameplay/PlayerSpawn.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::gameplay {

using PlayerStartDebugDrawWorld = world::SystemWorld<
    world::Reads<world::DebugDrawParams, world::FrameTime, PlayerStartComponent, world::TransformComponent>,
    world::Writes<world::DebugDrawBuffer>>;

void EmitPlayerStartDebugDraw(PlayerStartDebugDrawWorld& World);

}  // namespace plana::gameplay
