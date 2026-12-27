#pragma once

// Schedule: a split-flap board. Each cell turns through its own row of texts, one flap at a time, until it shows what
// the board wants. The board is worked out from how long the page has been open, so no cell keeps a state.

#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct ScheduledEventComponent {
    u32 Order = 0;
    std::string Time;
    core::StringId Event;
    u32 Channel = 0;
    core::StringId Remark;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScheduleBoardComponent {
    u32 Rows = 1;
    f32 FlapSec = 0.1f;
    f32 RowDelaySec = 0.0f;
    f32 StaySec = 10.0f;
    std::vector<core::StringId> Events;
    std::vector<core::StringId> Remarks;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FlapItem {
    std::string Key;
    std::string Digit;
    core::Vec2 FlapScale{1.0f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScheduleItem {
    std::vector<FlapItem> Digits;
    std::vector<FlapItem> Event;
    std::vector<FlapItem> Channel;
    std::vector<FlapItem> Remark;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScheduleResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::vector<ScheduleItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterScheduleComponents(gameplay::GameComponentRegistrar& Components);
void RegisterScheduleSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
