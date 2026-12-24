#pragma once

// Roster: the character window. One hero at a time is shown with a tab for the values, the gear, the skills and the
// voice lines. A hero is an entity, so a new one needs no code. RosterStage.h moves the camera and the faces.

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct HeroStat {
    core::StringId Name;
    f32 Base = 0.0f;
    f32 PerLevel = 0.0f;
    bool Percent = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HeroSkill {
    core::StringId Name;
    core::StringId Icon;
    core::StringId After;
    core::Vec2 Place{0.0f, 0.0f};
    u32 Level = 0;
    u32 MaxLevel = 1;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HeroLine {
    core::StringId Name;
    f32 ReadSec = 3.0f;
    f32 Happy = 0.0f;
    f32 Relaxed = 0.0f;
    f32 Sad = 0.0f;
    f32 Surprised = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HeroComponent {
    u32 Order = 0;
    core::StringId Name;
    core::StringId Path;
    core::StringId Element;
    u32 Stars = 5;
    u32 Level = 1;
    u32 MaxLevel = 1;
    f32 Experience = 0.0f;
    std::vector<HeroStat> Stats;
    u32 SkillPoints = 0;
    std::vector<HeroSkill> Skills;
    core::StringId Gear;
    std::vector<HeroLine> Lines;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HeroGearComponent {
    u32 Order = 0;
    core::StringId Kind;
    u32 Stars = 3;
    core::StringId Stat;
    f32 Amount = 0.0f;
    bool Percent = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterComponent {
    std::vector<core::StringId> Tabs;
    u32 Materials = 0;
    u32 MaterialsPerPress = 1;
    f32 ExperiencePerMaterial = 0.1f;
    f32 FillPerSec = 1.5f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterHeroItem {
    std::string Portrait;
    std::string NameKey;
    bool Current = false;
    bool Other = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterTabItem {
    std::string NameKey;
    bool Current = false;
    bool Other = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterStatItem {
    std::string NameKey;
    std::string Value;
    std::string Bonus;
    bool Raised = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterStarItem {
    bool Lit = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterGearItem {
    std::string NameKey;
    std::string Picture;
    std::string Holder;
    bool Held = false;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterSkillItem {
    std::string Left;
    std::string Top;
    std::string Icon;
    std::string Level;
    bool Known = false;
    bool Open = false;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The line from a skill to the one that opens it.
struct RosterLinkItem {
    std::string Left;
    std::string Top;
    std::string Width;
    core::Degrees Turn{};
    bool Lit = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterLineItem {
    std::string NameKey;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterResource {
    static constexpr std::string_view ResourceName = "Roster";

    bool Open = false;
    u32 Hero = 0;
    u32 Tab = 0;
    u32 Skill = 0;
    u32 Gear = 0;
    u32 Line = 0;
    f32 LineSec = 0.0f;
    core::Degrees Turn{};

    core::StringId TabName;
    bool ShowsStats = false;
    bool ShowsGear = false;
    bool ShowsSkills = false;
    bool ShowsRecord = false;
    std::vector<RosterHeroItem> Heroes;
    std::vector<RosterTabItem> Tabs;

    std::string NameKey;
    std::string TitleKey;
    std::string LatinKey;
    std::string QuoteKey;
    std::string PathKey;
    std::string ElementKey;
    std::string ElementSeal;
    std::vector<RosterStarItem> Stars;
    u32 Level = 0;
    u32 MaxLevel = 0;
    f32 ExperienceShown = 0.0f;
    std::string ExperienceFill;
    std::string AddedFill;
    std::vector<RosterStatItem> Stats;
    u32 Materials = 0;
    u32 Cost = 0;
    bool LevelUpRefused = false;

    std::vector<RosterGearItem> Gears;
    std::string GearNameKey;
    std::string GearNoteKey;
    std::string GearPicture;
    std::string GearStatKey;
    std::string GearStat;
    std::vector<RosterStarItem> GearStars;
    bool GearEquipped = false;
    bool GearTakenFromOther = false;

    std::vector<RosterSkillItem> Skills;
    std::vector<RosterLinkItem> Links;
    std::string SkillNameKey;
    std::string SkillNoteKey;
    std::string SkillIcon;
    std::string SkillLevel;
    u32 SkillPoints = 0;
    bool LearnRefused = false;

    std::vector<RosterLineItem> Lines;
    std::string LineKey;
    f32 LineRatio = 0.0f;
    bool Speaking = false;

    u32 HeroChanges = 0;
    u32 TabChanges = 0;
    u32 LevelUps = 0;
    u32 Learned = 0;
    u32 GearChanges = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterRosterComponents(gameplay::GameComponentRegistrar& Components);
void RegisterRosterSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
