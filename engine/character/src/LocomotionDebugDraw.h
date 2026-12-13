#pragma once

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"

namespace plana::character {

// What character.locomotion_debug_draw reads: shown characters, their animation, foot targets and move input.
using LocomotionDebugDrawWorld = world::SystemWorld<
    world::Reads<
        world::DebugDrawParams,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        anim::AnimatorRuntimeComponent,
        anim::FootPlacementRuntimeComponent,
        physics::CharacterMoveInputComponent>,
    world::Writes<world::DebugDrawBuffer>>;

// character.locomotion_debug_draw (Extract), with world::DebugDrawParams::Locomotion on: per character, for tuning
// locomotion by eye, the move input (blue arrow from the capsule), motion matching's predicted path (green) and the
// playing clip's own path (orange), the line from the capsule to the shown body root (white), pinned feet (red) and
// foot IK targets (yellow).
void EmitLocomotionDebugDraw(LocomotionDebugDrawWorld& ActiveWorld);

}  // namespace plana::character
