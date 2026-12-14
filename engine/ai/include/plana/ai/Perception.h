#pragma once

// What NPCs see and hear. An entity with PerceptionComponent looks for every PerceivableComponent entity in its sight
// cone that no collider hides, and listens to the noises sent since its last look:
//   World.SendRequest(ai::NoiseRequest{.Source = World.MakeRef(Player), .Position = Feet, .RangeM = 8.0f});
// ai.perceive writes what it found in the observer's PerceptionRuntimeComponent each tick; the game decides what an NPC
// does about it.

#include <string_view>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::ai {

// Defined in engine/ai/src only.
struct AiWriteKey;

// Lets the entity see and hear.
struct PerceptionComponent {
    // How far it sees, and half the width of its sight cone around its forward (core::Axis::Forward).
    f32 SightRangeM = 15.0f;
    core::Degrees SightHalfAngleDeg{45.0f};
    // Height of its eyes and ears above the entity's origin.
    f32 EyeHeightM = 1.6f;
    // How much of a noise's loudness gets through each collider between the noise and the ears.
    f32 WallPassFraction = 0.5f;
    // The quietest noise it notices, as a fraction of the noise's loudness at its source.
    f32 HearingThresholdFraction = 0.1f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Lets PerceptionComponent entities see the entity.
struct PerceivableComponent {
    // Height above the entity's origin of the point an observer looks at.
    f32 CenterHeightM = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What the entity saw and heard this tick (runtime only, never saved): ai.perceive adds it and is its only writer.
struct PerceptionRuntimeComponent {
    using WriteKey = AiWriteKey;
    using RuntimeOf = PerceptionComponent;

    // The nearest PerceivableComponent entity in sight, and where it stood; Seen resolves to nothing when none is.
    world::EntityRef Seen{};
    core::WorldPosition64 SeenPosition{0.0, 0.0, 0.0};
    // The loudest noise heard, and where it was; HeardLevelFraction is 0 when none was.
    f32 HeardLevelFraction = 0.0f;
    world::EntityRef HeardSource{};
    core::WorldPosition64 HeardPosition{0.0, 0.0, 0.0};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A noise at Position, heard up to RangeM away (fading with distance, and with every collider in the way). Sent by
// games (footsteps, a door slammed); ai.perceive takes it in PostPhysics, after the PostPhysics systems that send it,
// so it is heard the tick it is sent.
struct NoiseRequest {
    // What made it (it never hears itself); may be empty.
    world::EntityRef Source{};
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    f32 RangeM = 10.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// PerceptionComponent, PerceivableComponent, the runtime component and NoiseRequest
// (Runtime::RegisterEngineComponents).
void RegisterPerceptionTypes(world::World& TargetWorld);

// The perception system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   ai.perceive (PostPhysics): sight and hearing of every PerceptionComponent entity, after physics moved everything
[[nodiscard]] core::Result<void> AddPerceptionSystems(world::SystemScheduler& Systems);

}  // namespace plana::ai
