#pragma once

// A declarative state machine for NPCs, kept in a `.behavior.json` file that NPC prefabs name with BehaviorComponent:
//   {"schema_version": 1, "initial_state": "patrol", "transitions": [
//     {"from": "patrol", "to": "chase", "when": "SeesTarget"},
//     {"from": "chase", "to": "search", "when": "LostTarget", "after_sec": 8.0}]}
// The behavior runs on an AI controller (AiControllerComponent), like a player's input on a Player entity: the
// controller decides, and the entity it controls has the senses and the legs. Each transition moves the controller
// from one state to another when its condition holds: what the controlled entity perceives (plana/ai/Perception.h),
// how its walk goes (plana/navigation/Navigation.h), time, or an event the game sends. ai.run_behaviors moves the
// controller's BehaviorRuntimeComponent between states each tick; what an NPC does in a state (its speed, where it
// walks) is the game's.

#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/JsonFileLibrary.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::ai {

struct AiWriteKey;

inline constexpr i32 BehaviorSchemaVersion = 1;

enum class BehaviorCondition : u8 {
    SeesTarget,
    LostTarget,
    HearsNoise,
    Arrived,
    Unreachable,
    TimeInState,
    Event,
};

struct BehaviorTransition {
    core::StringId From;
    core::StringId To;
    BehaviorCondition When = BehaviorCondition::TimeInState;
    f32 AfterSec = 0.0f;
    core::StringId Event;
};

struct BehaviorDescription {
    core::StringId InitialState;
    std::vector<BehaviorTransition> Transitions;
};

struct BehaviorFormat {
    using Document = BehaviorDescription;
    static constexpr std::string_view Name = "Behavior";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Behavior, core::Json& Out);
};

using BehaviorLibrary = platform::JsonFileLibrary<BehaviorFormat>;

class BehaviorService {
public:
    static constexpr std::string_view ServiceName = "BehaviorService";

    [[nodiscard]] BehaviorLibrary& GetBehaviors() noexcept {
        return Behaviors;
    }

private:
    BehaviorLibrary Behaviors;
};

struct AiControllerComponent {
    world::EntityRef Controlled{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BehaviorComponent {
    core::BehaviorPath Behavior;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BehaviorRuntimeComponent {
    using WriteKey = AiWriteKey;
    using RuntimeOf = BehaviorComponent;

    core::StringId State;
    u32 StateTicks = 0;
    u32 SinceSeenTicks = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BehaviorEventRequest {
    world::EntityRef Agent{};
    core::StringId Event;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterBehaviorTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddBehaviorSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    BehaviorService& Behaviors
);

}  // namespace plana::ai
