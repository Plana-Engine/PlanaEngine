#pragma once

#include <string>
#include <string_view>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

// The humanoid bridge between animation and physics (AGENTS.md rule `scheduled-systems`):
// - runtime.root_motion_handoff (PrePhysics): sends the animation's root motion and turn of the last tick to the
//   character (CharacterRootMotionRequest / CharacterAnimationTurnRequest), or moves an entity without a character.
// - runtime.ragdoll_activation (PrePhysics): takes RagdollActivateRequest (from game systems, DevTools or agent RPC)
//   and activates the 11-limb Jolt Ragdoll from the animated pose with the impulse, or pushes one already active.
//   Deciding when a hit should knock a character down is game logic (e.g. a car hitting a pedestrian), not the
//   engine's.
// - runtime.humanoid_post_physics (PostPhysics): sends character movement and posture, and the limb poses of active
//   ragdolls, to the animation, and solves physics-raycast Foot Placement IK (FootPlacementRuntimeComponent).
// - runtime.locomotion_debug_draw (Extract): the locomotion debug lines (LocomotionDebugDraw.h).
[[nodiscard]] core::Result<void> AddHumanoidSystems(world::SystemScheduler& Systems);

}  // namespace plana::runtime
