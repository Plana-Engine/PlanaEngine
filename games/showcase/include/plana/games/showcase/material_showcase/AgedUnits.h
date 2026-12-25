#pragma once

// AgedUnits: a row of units built from the same materials, each aged in its own way. The sliders of the screen age the
// chosen unit, and the parts of the unit follow through the shader params of their MaterialOverride.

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

struct AgedUnitComponent {
    u32 Order = 0;
    core::StringId Name;
    core::Vec3 LabelOffsetM{0.0f, 0.0f, 0.0f};
    // x wetness, y dirt, z wear, as in LayeredSurface.slang.
    core::Vec3 Aging{0.0f, 0.0f, 0.0f};
    f32 FollowPerSec = 3.0f;
    bool Placed = false;
    core::Vec3 Goal{0.0f, 0.0f, 0.0f};
    core::Vec3 Shown{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AgedUnitItem {
    std::string NameKey;
    core::WorldPosition64 LabelPosition{};
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UnitViewItem {
    std::string NameKey;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AgedUnitsResource {
    static constexpr std::string_view ResourceName = "AgedUnits";

    u32 Unit = 0;
    u32 View = 0;
    bool ShowsRow = true;
    bool ShowsUnit = false;
    u32 Changes = 0;
    std::string TitleKey;
    std::string NoteKey;
    f32 Wetness = 0.0f;
    f32 Dirt = 0.0f;
    f32 Wear = 0.0f;
    std::vector<AgedUnitItem> Units;
    std::vector<UnitViewItem> Views;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterAgedUnitsComponents(gameplay::GameComponentRegistrar& Components);
void RegisterAgedUnitsSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
