#pragma once

#include "plana/core/Result.h"
#include "plana/world/SystemScheduler.h"

namespace plana::character {

// The humanoid bridge between animation and physics (AGENTS.md rule `scheduled-systems`):
// - character.root_motion_handoff (PrePhysics): sends the animation's root motion and turn of the last tick to the
//   character (CharacterRootMotionRequest / CharacterAnimationTurnRequest), or moves an entity without a character.
// - character.ragdoll_activation (PrePhysics): takes RagdollActivateRequest (from game systems, DevTools or agent RPC)
//   and activates the 11-limb Jolt Ragdoll from the animated pose with the impulse, or pushes one already active.
//   Deciding when a hit should knock a character down is game logic (e.g. a car hitting a pedestrian), not the
//   engine's.
// - character.humanoid_post_physics (PostPhysics): sends character movement and posture, and the limb poses of active
//   ragdolls, to the animation, and solves physics-raycast Foot Placement IK (FootPlacementRuntimeComponent).
// - character.locomotion_debug_draw (Extract): the locomotion debug lines (LocomotionDebugDraw.h).
[[nodiscard]] core::Result<void> AddCharacterSystems(world::SystemScheduler& Systems);

}  // namespace plana::character
