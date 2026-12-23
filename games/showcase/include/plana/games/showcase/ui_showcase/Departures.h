#pragma once

// Departures: a split-flap board. Each cell turns through its own row of texts, one flap at a time, until it shows what
// the board wants. The board is worked out from how long the page has been open, so no cell keeps a state.

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct DepartureComponent {
    u32 Order = 0;
    std::string Time;
    core::StringId Place;
    u32 Pier = 0;
    core::StringId Remark;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DepartureBoardComponent {
    u32 Rows = 1;
    f32 FlapSec = 0.1f;
    f32 RowDelaySec = 0.0f;
    f32 StaySec = 10.0f;
    std::vector<core::StringId> Places;
    std::vector<core::StringId> Remarks;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FlapItem {
    std::string Key;
    std::string Digit;
    core::Vec2 FlapScale{1.0f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DepartureItem {
    std::vector<FlapItem> Digits;
    std::vector<FlapItem> Place;
    std::vector<FlapItem> Pier;
    std::vector<FlapItem> Remark;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DeparturesResource {
    static constexpr std::string_view ResourceName = "Departures";

    std::vector<DepartureItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterDeparturesComponents(gameplay::GameComponentRegistrar& Components);
void RegisterDeparturesSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
