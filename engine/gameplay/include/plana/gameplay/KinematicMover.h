#pragma once

// Kinematic movers: doors, lids, lifts and platforms that move between poses when the game asks. An entity with
// KinematicMoverComponent rests where the scene puts it; a MoverMoveRequest moves its Transform (relative to its
// ChildOf parent) to a pose given as an offset from that rest pose, at constant speed over MoveDurationSec, and a
// MoverReachedMessage says when it arrives. The mover is the only writer of that Transform (AGENTS.md rule
// `write-owner`), so give it no dynamic rigid body; a kinematic RigidBody follows it and pushes what it meets.
//   Open:  MoverMoveRequest{.Mover = Door, .RotationOffset = glm::angleAxis(OpenYawRad, core::Axis::Up)}
//   Close: MoverMoveRequest{.Mover = Door}  (offset zero: back to rest)

#include <type_traits>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

// Makes the entity a kinematic mover (set in the scene).
struct KinematicMoverComponent {
    // How long one move takes, whatever its length.
    f32 MoveDurationSec = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

// Where a mover rests and where it is going (runtime only, never saved): gameplay.kinematic_mover adds it and is its
// only writer.
struct KinematicMoverRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = KinematicMoverComponent;

    // The Transform the mover had on its first tick; move offsets are taken from it.
    core::WorldPosition64 RestPosition{0.0, 0.0, 0.0};
    core::Quat RestRotation{1.0f, 0.0f, 0.0f, 0.0f};
    // The move under way: from where it started to where it ends, and how far along it is.
    core::WorldPosition64 FromPosition{0.0, 0.0, 0.0};
    core::Quat FromRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::WorldPosition64 ToPosition{0.0, 0.0, 0.0};
    core::Quat ToRotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 MoveProgressFraction = 0.0f;
    bool Moving = false;
    bool HasRest = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Moves Mover to its rest pose shifted by OffsetM (in its parent's axes) and turned by RotationOffset (in its own
// axes, about its origin: put a door's origin on its hinge). A request during a move starts the new move from where the
// mover is. Taken by gameplay.kinematic_mover.
struct MoverMoveRequest {
    world::EntityRef Mover{};
    core::Vec3 OffsetM{0.0f, 0.0f, 0.0f};
    core::Quat RotationOffset{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Written by gameplay.kinematic_mover on the tick a mover reaches the end of its move.
struct MoverReachedMessage {
    using IsMessage = std::true_type;

    world::EntityRef Mover{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers the mover component, its runtime component, MoverMoveRequest and MoverReachedMessage
// (Runtime::RegisterEngineComponents).
void RegisterKinematicMoverTypes(world::World& TargetWorld);

// The mover system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   gameplay.kinematic_mover (PrePhysics): takes MoverMoveRequest and moves every mover one tick along, before
//   physics.sync_from_world carries the new Transform to a kinematic body
[[nodiscard]] core::Result<void> AddKinematicMoverSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
