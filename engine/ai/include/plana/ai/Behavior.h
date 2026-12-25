#pragma once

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
    NotSeenFor,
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
    static constexpr bool OutsideSimulation = true;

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
    f32 StateSec = 0.0f;
    f32 SinceSeenSec = 0.0f;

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
