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

struct KinematicMoverComponent {
    f32 MoveDurationSec = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

struct KinematicMoverRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = KinematicMoverComponent;

    core::WorldPosition64 RestPosition{0.0, 0.0, 0.0};
    core::Quat RestRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::WorldPosition64 FromPosition{0.0, 0.0, 0.0};
    core::Quat FromRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::WorldPosition64 ToPosition{0.0, 0.0, 0.0};
    core::Quat ToRotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 MoveProgressFraction = 0.0f;
    bool Moving = false;
    bool HasRest = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MoverMoveRequest {
    world::EntityRef Mover{};
    core::Vec3 OffsetM{0.0f, 0.0f, 0.0f};
    core::Quat RotationOffset{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MoverReachedMessage {
    using IsMessage = std::true_type;

    world::EntityRef Mover{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterKinematicMoverTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddKinematicMoverSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
