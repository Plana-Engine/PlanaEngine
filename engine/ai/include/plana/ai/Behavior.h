#pragma once

// A declarative state machine for NPCs, kept in a `.behavior.json` file that NPC prefabs name with BehaviorComponent:
//   {"schema_version": 1, "initial_state": "patrol", "transitions": [
//     {"from": "patrol", "to": "chase", "when": "SeesTarget"},
//     {"from": "chase", "to": "search", "when": "LostTarget", "after_sec": 8.0}]}
// Each transition moves the entity from one state to another when its condition holds: what the entity perceives
// (plana/ai/Perception.h), how its walk goes (plana/ai/Navigation.h), time, or an event the game sends.
// ai.run_behaviors moves the entity's BehaviorRuntimeComponent between states each tick; what an NPC does in a state
// (its speed, where it walks) is the game's.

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

// Defined in engine/ai/src only.
struct AiWriteKey;

inline constexpr i32 BehaviorSchemaVersion = 1;

enum class BehaviorCondition : u8 {
    // The entity sees something (PerceptionRuntimeComponent::Seen).
    SeesTarget,
    // The entity has seen nothing for after_sec.
    LostTarget,
    // The entity heard a noise this tick (PerceptionRuntimeComponent::HeardLevelFraction above 0).
    HearsNoise,
    // The entity's walk arrived, or cannot reach its destination (NavigationAgentRuntimeComponent::Status).
    Arrived,
    Unreachable,
    // The entity has been in the from state for after_sec.
    TimeInState,
    // The game sent a BehaviorEventRequest with event for the entity this tick.
    Event,
};

struct BehaviorTransition {
    core::StringId From;
    core::StringId To;
    BehaviorCondition When = BehaviorCondition::TimeInState;
    // For LostTarget and TimeInState.
    f32 AfterSec = 0.0f;
    // For Event.
    core::StringId Event;
};

// A `.behavior.json`: the state an entity starts in, and its transitions. In each tick the first transition from its
// state whose condition holds is taken (at most one a tick).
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

// Loaded behavior files by logical path (`game://behaviors/chaser.behavior.json`).
using BehaviorLibrary = platform::JsonFileLibrary<BehaviorFormat>;

// The behavior files the level's entities use (an engine service: files read again on demand, so losing it changes
// nothing).
class BehaviorService {
public:
    static constexpr std::string_view ServiceName = "BehaviorService";

    [[nodiscard]] BehaviorLibrary& GetBehaviors() noexcept {
        return Behaviors;
    }

private:
    BehaviorLibrary Behaviors;
};

// Lets the entity move through the states of a behavior file.
struct BehaviorComponent {
    core::BehaviorPath Behavior;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The entity's state (runtime only, never saved): ai.run_behaviors adds it and is its only writer.
struct BehaviorRuntimeComponent {
    using WriteKey = AiWriteKey;
    using RuntimeOf = BehaviorComponent;

    // Empty until the first tick with the file loaded, which enters its initial state.
    core::StringId State;
    // Ticks counted, so a duration in a file ends on the same tick at every tick rate's rounding (after_sec is rounded
    // to the nearest tick).
    u32 StateTicks = 0;
    // Ticks since the entity last saw something (counted from the start when it never did).
    u32 SinceSeenTicks = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// An event for an Event transition of Agent's behavior; taken by ai.run_behaviors.
struct BehaviorEventRequest {
    world::EntityRef Agent{};
    core::StringId Event;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// BehaviorComponent, its runtime component and BehaviorEventRequest (Runtime::RegisterEngineComponents).
void RegisterBehaviorTypes(world::World& TargetWorld);

// The behavior system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   ai.run_behaviors (PostPhysics): moves every behavior between states, after ai.perceive
[[nodiscard]] core::Result<void> AddBehaviorSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    BehaviorService& Behaviors
);

}  // namespace plana::ai
