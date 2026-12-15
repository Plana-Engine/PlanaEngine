#pragma once

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"

namespace plana::character {

using LocomotionDebugDrawWorld = world::SystemWorld<
    world::Reads<
        world::DebugDrawParams,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        anim::AnimatorRuntimeComponent,
        anim::FootPlacementRuntimeComponent,
        physics::CharacterMoveInputComponent>,
    world::Writes<world::DebugDrawBuffer>>;

void EmitLocomotionDebugDraw(LocomotionDebugDrawWorld& ActiveWorld);

}  // namespace plana::character
