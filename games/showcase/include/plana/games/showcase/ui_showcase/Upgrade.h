#pragma once

// Upgrade: strengthening a piece of gear with materials. The screen shows each value now and after the next upgrade.

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct GearStat {
    core::StringId Name;
    f32 Base = 0.0f;
    f32 PerLevel = 0.0f;
    bool Percent = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GearComponent {
    core::StringId Kind;
    u32 Stars = 1;
    u32 MaxStars = 5;
    u32 Level = 1;
    u32 MaxLevel = 1;
    f32 Experience = 0.0f;
    f32 ExperiencePerMaterial = 0.5f;
    u32 Materials = 0;
    u32 MaterialsPerUpgrade = 1;
    std::vector<GearStat> Stats;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GearStatItem {
    std::string NameKey;
    std::string Now;
    std::string Next;
    bool Grows = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct StarItem {
    bool Lit = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UpgradeResource {
    static constexpr std::string_view ResourceName = "Upgrade";

    std::string NameKey;
    std::string NoteKey;
    u32 Level = 0;
    u32 MaxLevel = 0;
    f32 ExperienceShown = 0.0f;
    std::string ExperienceFill;
    std::string AddedFill;
    std::string ExperiencePercent;
    std::vector<StarItem> Stars;
    std::vector<GearStatItem> Stats;
    u32 Materials = 0;
    u32 Cost = 0;
    bool Refused = false;
    u32 Upgrades = 0;
    u32 LevelUps = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterUpgradeComponents(gameplay::GameComponentRegistrar& Components);
void RegisterUpgradeSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
