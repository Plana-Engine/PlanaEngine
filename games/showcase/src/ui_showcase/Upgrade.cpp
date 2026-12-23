#include "plana/games/showcase/ui_showcase/Upgrade.h"

#include <algorithm>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId UpgradeAction = "ui_showcase.upgrade_gear"_id;
constexpr core::StringId RefillAction = "ui_showcase.refill_materials"_id;
// How fast the bar follows the experience.
constexpr f32 FillPerSec = 1.6f;

using UpdateUpgradeWorld = gameplay::
    GameWorld<world::Reads<gameplay::UiActionMessage, world::FixedTime>, world::Writes<UpgradeResource, GearComponent>>;

[[nodiscard]] bool CanUpgrade(const GearComponent& Gear) {
    return Gear.Level < Gear.MaxLevel && Gear.Materials >= Gear.MaterialsPerUpgrade;
}

[[nodiscard]] f32 AddedExperience(const GearComponent& Gear) {
    return Gear.ExperiencePerMaterial * static_cast<f32>(Gear.MaterialsPerUpgrade);
}

void UpgradeGear(GearComponent& Gear, UpgradeResource& Shown) {
    if (!CanUpgrade(Gear)) {
        return;
    }
    Gear.Materials -= Gear.MaterialsPerUpgrade;
    Gear.Experience += AddedExperience(Gear);
    while (Gear.Experience >= 1.0f && Gear.Level < Gear.MaxLevel) {
        Gear.Experience -= 1.0f;
        ++Gear.Level;
        ++Shown.LevelUps;
    }
    Gear.Experience = Gear.Level == Gear.MaxLevel ? 0.0f : Gear.Experience;
    ++Shown.Upgrades;
}

[[nodiscard]] std::string ValueAt(const GearStat& Stat, u32 Level) {
    const f32 Value = Stat.Base + (Stat.PerLevel * static_cast<f32>(Level - 1));
    return Stat.Percent ? std::format("{:.1f}%", Value) : std::format("{:.0f}", Value);
}

// The bar runs to the end and starts again when the gear reached a level.
void FollowExperience(UpgradeResource& Shown, const GearComponent& Gear, f32 DeltaSec) {
    const bool Reached = Gear.Level > Shown.Level && Shown.Level != 0;
    const f32 Goal = Reached ? 1.0f : Gear.Experience;
    Shown.ExperienceShown = Shown.Level == 0 ? Goal : std::min(Shown.ExperienceShown + (FillPerSec * DeltaSec), Goal);
    if (Reached && Shown.ExperienceShown >= 1.0f) {
        Shown.ExperienceShown = 0.0f;
        ++Shown.Level;
    } else if (!Reached) {
        Shown.Level = Gear.Level;
    }
}

void UpdateUpgrade(UpdateUpgradeWorld& World) {
    UpgradeResource& Shown = World.GetResource<UpgradeResource>();
    const world::EntityId Entity = World.Find<GearComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    GearComponent& Gear = World.Get<GearComponent>(Entity);
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == UpgradeAction) {
            UpgradeGear(Gear, Shown);
        } else if (Message.Action == RefillAction) {
            Gear.Materials += Gear.MaterialsPerUpgrade;
        }
    }
    FollowExperience(Shown, Gear, World.GetResource<world::FixedTime>().DeltaSec);
    const bool Highest = Gear.Level >= Gear.MaxLevel;
    const f32 After = Highest ? 0.0f : std::min(Shown.ExperienceShown + AddedExperience(Gear), 1.0f);
    Shown.NameKey = std::format("gear.{}", Gear.Kind.GetText());
    Shown.NoteKey = std::format("gear.{}.note", Gear.Kind.GetText());
    Shown.MaxLevel = Gear.MaxLevel;
    Shown.ExperienceFill = std::format("{:.1f}%", 100.0f * Shown.ExperienceShown);
    Shown.AddedFill = std::format("{:.1f}%", 100.0f * After);
    Shown.ExperiencePercent = std::format("{:.0f}", 100.0f * Shown.ExperienceShown);
    Shown.Materials = Gear.Materials;
    Shown.Cost = Gear.MaterialsPerUpgrade;
    Shown.Refused = !CanUpgrade(Gear);
    Shown.Stars.clear();
    for (u32 Star = 0; Star < Gear.MaxStars; ++Star) {
        Shown.Stars.push_back(StarItem{.Lit = Star < Gear.Stars});
    }
    Shown.Stats.clear();
    for (const GearStat& Stat : Gear.Stats) {
        Shown.Stats.push_back(
            GearStatItem{
                .NameKey = std::format("stat.{}", Stat.Name.GetText()),
                .Now = ValueAt(Stat, Shown.Level),
                .Next = ValueAt(Stat, Shown.Level + 1),
                .Grows = !Highest,
            }
        );
    }
}

}  // namespace

const core::TypeDescriptor& GearStat::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GearStat>("UI showcase: a value of a piece of gear")
            .Field("Name", &GearStat::Name)
            .Describe("Its text is the key stat.<Name>")
            .Field("Base", &GearStat::Base)
            .Field("PerLevel", &GearStat::PerLevel)
            .Field("Percent", &GearStat::Percent)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GearComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GearComponent>("UI showcase: a piece of gear that can be upgraded")
            .Field("Kind", &GearComponent::Kind)
            .Describe("Its text is the key gear.<Kind>")
            .Field("Stars", &GearComponent::Stars)
            .Field("MaxStars", &GearComponent::MaxStars)
            .Field("Level", &GearComponent::Level)
            .Field("MaxLevel", &GearComponent::MaxLevel)
            .Field("Experience", &GearComponent::Experience)
            .Describe("Of what the next level takes, 0 to 1")
            .Field("ExperiencePerMaterial", &GearComponent::ExperiencePerMaterial)
            .Field("Materials", &GearComponent::Materials)
            .Field("MaterialsPerUpgrade", &GearComponent::MaterialsPerUpgrade)
            .Field("Stats", &GearComponent::Stats)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GearStatItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GearStatItem>("UI showcase: a value of the gear, as the screen shows it")
            .Field("NameKey", &GearStatItem::NameKey)
            .Field("Now", &GearStatItem::Now)
            .Field("Next", &GearStatItem::Next)
            .Field("Grows", &GearStatItem::Grows)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& StarItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<StarItem>("UI showcase: a star of the gear").Field("Lit", &StarItem::Lit).Build();
    return Descriptor;
}

const core::TypeDescriptor& UpgradeResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<UpgradeResource>("UI showcase: the gear as its screen shows it")
            .Field("NameKey", &UpgradeResource::NameKey)
            .ReadOnly()
            .Field("NoteKey", &UpgradeResource::NoteKey)
            .ReadOnly()
            .Field("Level", &UpgradeResource::Level)
            .ReadOnly()
            .Field("MaxLevel", &UpgradeResource::MaxLevel)
            .ReadOnly()
            .Field("ExperienceShown", &UpgradeResource::ExperienceShown)
            .ReadOnly()
            .Field("ExperienceFill", &UpgradeResource::ExperienceFill)
            .ReadOnly()
            .Field("AddedFill", &UpgradeResource::AddedFill)
            .Describe("How far the next upgrade fills the bar")
            .ReadOnly()
            .Field("ExperiencePercent", &UpgradeResource::ExperiencePercent)
            .ReadOnly()
            .Field("Stars", &UpgradeResource::Stars)
            .ReadOnly()
            .Field("Stats", &UpgradeResource::Stats)
            .ReadOnly()
            .Field("Materials", &UpgradeResource::Materials)
            .ReadOnly()
            .Field("Cost", &UpgradeResource::Cost)
            .ReadOnly()
            .Field("Refused", &UpgradeResource::Refused)
            .Describe("Too few materials, or the highest level")
            .ReadOnly()
            .Field("Upgrades", &UpgradeResource::Upgrades)
            .ReadOnly()
            .Field("LevelUps", &UpgradeResource::LevelUps)
            .ReadOnly()
            .Build();
    return Descriptor;
}

void RegisterUpgradeComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<GearComponent>();
    Components.RegisterGameResource<UpgradeResource>();
    Components.RegisterUiAction(UpgradeAction.GetText());
    Components.RegisterUiAction(RefillAction.GetText());
}

void RegisterUpgradeSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.update_upgrade", .Stage = world::SystemStage::Gameplay}, UpdateUpgrade);
}

}  // namespace plana::games::showcase
