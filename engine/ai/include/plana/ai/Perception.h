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

struct AiWriteKey;

struct PerceptionComponent {
    f32 SightRangeM = 15.0f;
    core::Degrees SightHalfAngleDeg{45.0f};
    f32 EyeHeightM = 1.6f;
    f32 WallPassFraction = 0.5f;
    f32 HearingThresholdFraction = 0.1f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PerceivableComponent {
    f32 CenterHeightM = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PerceptionRuntimeComponent {
    using WriteKey = AiWriteKey;
    using RuntimeOf = PerceptionComponent;

    world::EntityRef Seen{};
    core::WorldPosition64 SeenPosition{0.0, 0.0, 0.0};
    f32 HeardLevelFraction = 0.0f;
    world::EntityRef HeardSource{};
    core::WorldPosition64 HeardPosition{0.0, 0.0, 0.0};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NoiseRequest {
    world::EntityRef Source{};
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    f32 RangeM = 10.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterPerceptionTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddPerceptionSystems(world::SystemScheduler& Systems);

}  // namespace plana::ai
