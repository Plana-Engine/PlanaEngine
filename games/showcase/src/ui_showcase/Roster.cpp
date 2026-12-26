#include "plana/games/showcase/ui_showcase/Roster.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId RosterPage = "character"_id;
constexpr core::StringId HeroAction = "ui_showcase.select_hero"_id;
constexpr core::StringId TabAction = "ui_showcase.select_hero_tab"_id;
constexpr core::StringId LevelAction = "ui_showcase.level_hero_up"_id;
constexpr core::StringId GearAction = "ui_showcase.select_hero_gear"_id;
constexpr core::StringId EquipAction = "ui_showcase.equip_hero_gear"_id;
constexpr core::StringId SkillAction = "ui_showcase.select_hero_skill"_id;
constexpr core::StringId LearnAction = "ui_showcase.learn_hero_skill"_id;
constexpr core::StringId LineAction = "ui_showcase.play_hero_line"_id;
constexpr core::StringId TurnAction = "ui_showcase.turn_hero"_id;

using UpdateRosterWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, HeroGearComponent, UiPagesResource, world::FixedTime>,
    world::Writes<RosterResource, RosterComponent, HeroComponent>>;

struct Carried {
    std::vector<HeroComponent*> Heroes;
    std::vector<HeroGearComponent> Gears;
};

Carried CollectSorted(UpdateRosterWorld& World) {
    Carried Found;
    World.Each<HeroComponent>([&](world::EntityId /*Entity*/, HeroComponent& Hero) {
        Found.Heroes.push_back(&Hero);
    });
    World.Each<HeroGearComponent>([&](world::EntityId /*Entity*/, const HeroGearComponent& Gear) {
        Found.Gears.push_back(Gear);
    });
    std::ranges::sort(Found.Heroes, {}, [](const HeroComponent* Hero) {
        return Hero->Order;
    });
    std::ranges::sort(Found.Gears, {}, &HeroGearComponent::Order);
    return Found;
}

[[nodiscard]] std::string PictureOf(std::string_view Folder, core::StringId Name, std::string_view Extension) {
    return std::format("game://ui/ui_showcase/{}/{}{}", Folder, Name.GetText(), Extension);
}

[[nodiscard]] std::string Percent(f32 Ratio) {
    return std::format("{:.1f}%", 100.0f * Ratio);
}

[[nodiscard]] u32 GearIndex(const Carried& Found, core::StringId Kind) {
    const auto Place = std::ranges::find(Found.Gears, Kind, &HeroGearComponent::Kind);
    return Place == Found.Gears.end() ? 0u : static_cast<u32>(Place - Found.Gears.begin());
}

[[nodiscard]] HeroComponent* TryHolderOf(const Carried& Found, core::StringId Kind) {
    const auto Holder = std::ranges::find(Found.Heroes, Kind, &HeroComponent::Gear);
    return Holder == Found.Heroes.end() ? nullptr : *Holder;
}

[[nodiscard]] const HeroSkill* TrySkill(const HeroComponent& Hero, core::StringId Name) {
    const auto Skill = std::ranges::find(Hero.Skills, Name, &HeroSkill::Name);
    return Skill == Hero.Skills.end() ? nullptr : &*Skill;
}

[[nodiscard]] bool IsOpen(const HeroComponent& Hero, const HeroSkill& Skill) {
    const HeroSkill* Before = TrySkill(Hero, Skill.After);
    return Before == nullptr || Before->Level > 0;
}

[[nodiscard]] bool CanLearn(const HeroComponent& Hero, const HeroSkill& Skill) {
    return Hero.SkillPoints > 0 && Skill.Level < Skill.MaxLevel && IsOpen(Hero, Skill);
}

[[nodiscard]] bool CanLevelUp(const RosterComponent& Roster, const HeroComponent& Hero) {
    return Hero.Level < Hero.MaxLevel && Roster.Materials >= Roster.MaterialsPerPress;
}

[[nodiscard]] f32 AddedExperience(const RosterComponent& Roster) {
    return Roster.ExperiencePerMaterial * static_cast<f32>(Roster.MaterialsPerPress);
}

void LevelUp(RosterComponent& Roster, HeroComponent& Hero, RosterResource& Shown) {
    if (!CanLevelUp(Roster, Hero)) {
        return;
    }
    Roster.Materials -= Roster.MaterialsPerPress;
    Hero.Experience += AddedExperience(Roster);
    while (Hero.Experience >= 1.0f && Hero.Level < Hero.MaxLevel) {
        Hero.Experience -= 1.0f;
        ++Hero.Level;
        ++Shown.LevelUps;
    }
    Hero.Experience = Hero.Level == Hero.MaxLevel ? 0.0f : Hero.Experience;
}

// Gear that another hero holds changes places with the gear of this one, so nobody is left without any.
void Equip(const Carried& Found, HeroComponent& Hero, RosterResource& Shown) {
    const core::StringId Kind = Found.Gears[Shown.Gear].Kind;
    if (Hero.Gear == Kind) {
        return;
    }
    if (HeroComponent* Holder = TryHolderOf(Found, Kind)) {
        Holder->Gear = Hero.Gear;
    }
    Hero.Gear = Kind;
    ++Shown.GearChanges;
}

void Learn(HeroComponent& Hero, RosterResource& Shown) {
    HeroSkill& Skill = Hero.Skills[Shown.Skill];
    if (CanLearn(Hero, Skill)) {
        --Hero.SkillPoints;
        ++Skill.Level;
        ++Shown.Learned;
    }
}

void ShowHero(const Carried& Found, RosterResource& Shown, u32 Hero) {
    Shown.Hero = Hero;
    Shown.Skill = 0;
    Shown.Line = 0;
    Shown.LineSec = 0.0f;
    Shown.Turn = core::Degrees{};
    Shown.Gear = GearIndex(Found, Found.Heroes[Hero]->Gear);
    Shown.Level = Found.Heroes[Hero]->Level;
    Shown.ExperienceShown = Found.Heroes[Hero]->Experience;
    ++Shown.HeroChanges;
}

void ChooseItem(
    const Carried& Found,
    const RosterComponent& Roster,
    RosterResource& Shown,
    core::StringId Action,
    u32 Item
) {
    const HeroComponent& Hero = *Found.Heroes[Shown.Hero];
    if (Action == HeroAction && Item < Found.Heroes.size() && Item != Shown.Hero) {
        ShowHero(Found, Shown, Item);
    } else if (Action == TabAction && Item < Roster.Tabs.size() && Item != Shown.Tab) {
        Shown.Tab = Item;
        Shown.LineSec = 0.0f;
        ++Shown.TabChanges;
    } else if (Action == GearAction && Item < Found.Gears.size()) {
        Shown.Gear = Item;
    } else if (Action == SkillAction && Item < Hero.Skills.size()) {
        Shown.Skill = Item;
    } else if (Action == LineAction && Item < Hero.Lines.size()) {
        Shown.Line = Item;
        Shown.LineSec = 0.0f;
    }
}

void ApplyActions(UpdateRosterWorld& World, const Carried& Found, RosterComponent& Roster, RosterResource& Shown) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        HeroComponent& Hero = *Found.Heroes[Shown.Hero];
        if (Message.Action == LevelAction) {
            LevelUp(Roster, Hero, Shown);
        } else if (Message.Action == EquipAction) {
            Equip(Found, Hero, Shown);
        } else if (Message.Action == LearnAction) {
            Learn(Hero, Shown);
        } else if (Message.Action == TurnAction && Message.Value.Slider) {
            Shown.Turn = core::Degrees{*Message.Value.Slider};
        } else if (Message.Item) {
            ChooseItem(Found, Roster, Shown, Message.Action, *Message.Item);
        }
    }
}

// The bar runs to its end and starts again for every level that was reached.
void FollowExperience(RosterResource& Shown, const HeroComponent& Hero, f32 StepRatio) {
    const bool Reached = Hero.Level > Shown.Level;
    const f32 Goal = Reached ? 1.0f : Hero.Experience;
    Shown.ExperienceShown = std::min(Shown.ExperienceShown + StepRatio, Goal);
    if (Reached && Shown.ExperienceShown >= 1.0f) {
        Shown.ExperienceShown = 0.0f;
        ++Shown.Level;
    }
}

[[nodiscard]] std::string ValueText(f32 Value, bool IsPercent) {
    return IsPercent ? std::format("{:.1f}%", Value) : std::format("{:.0f}", Value);
}

[[nodiscard]] std::vector<RosterStarItem> StarItems(u32 Lit) {
    constexpr u32 MostStars = 5;
    std::vector<RosterStarItem> Stars(MostStars);
    for (u32 Star = 0; Star < MostStars; ++Star) {
        Stars[Star].Lit = Star < Lit;
    }
    return Stars;
}

void DescribeLists(const Carried& Found, const RosterComponent& Roster, RosterResource& Shown) {
    Shown.Heroes.clear();
    for (const HeroComponent* Hero : Found.Heroes) {
        Shown.Heroes.push_back(
            RosterHeroItem{
                .Portrait = PictureOf("heroes", Hero->Name, ".png"),
                .NameKey = std::format("hero.{}", Hero->Name.GetText()),
                .Current = Shown.Heroes.size() == Shown.Hero,
                .Other = Shown.Heroes.size() != Shown.Hero,
            }
        );
    }
    Shown.Tabs.clear();
    for (const core::StringId Tab : Roster.Tabs) {
        Shown.Tabs.push_back(
            RosterTabItem{
                .NameKey = std::format("hero_tab.{}", Tab.GetText()),
                .Current = Shown.Tabs.size() == Shown.Tab,
                .Other = Shown.Tabs.size() != Shown.Tab,
            }
        );
    }
    Shown.TabName = Roster.Tabs[Shown.Tab];
    Shown.ShowsStats = Shown.TabName == "stats"_id;
    Shown.ShowsGear = Shown.TabName == "gear"_id;
    Shown.ShowsSkills = Shown.TabName == "skills"_id;
    Shown.ShowsRecord = Shown.TabName == "record"_id;
}

void DescribeHero(
    const Carried& Found,
    const RosterComponent& Roster,
    const HeroComponent& Hero,
    RosterResource& Shown
) {
    Shown.NameKey = std::format("hero.{}", Hero.Name.GetText());
    Shown.TitleKey = std::format("hero.{}.title", Hero.Name.GetText());
    Shown.LatinKey = std::format("hero.{}.latin", Hero.Name.GetText());
    Shown.QuoteKey = std::format("hero.{}.quote", Hero.Name.GetText());
    Shown.PathKey = std::format("path.{}", Hero.Path.GetText());
    Shown.ElementKey = std::format("element.{}", Hero.Element.GetText());
    Shown.ElementSeal = PictureOf("seals", Hero.Element, ".png");
    Shown.Stars = StarItems(Hero.Stars);
    Shown.MaxLevel = Hero.MaxLevel;
    Shown.ExperienceFill = Percent(Shown.ExperienceShown);
    Shown.LevelUpRefused = !CanLevelUp(Roster, Hero);
    Shown.AddedFill = Percent(
        Shown.LevelUpRefused ? Shown.ExperienceShown : std::min(Shown.ExperienceShown + AddedExperience(Roster), 1.0f)
    );
    Shown.Materials = Roster.Materials;
    Shown.Cost = Roster.MaterialsPerPress;
    Shown.Stats.clear();
    for (const HeroStat& Stat : Hero.Stats) {
        f32 Bonus = 0.0f;
        for (const HeroGearComponent& Gear : Found.Gears) {
            Bonus += Gear.Kind == Hero.Gear && Gear.Stat == Stat.Name ? Gear.Amount : 0.0f;
        }
        Shown.Stats.push_back(
            RosterStatItem{
                .NameKey = std::format("stat.{}", Stat.Name.GetText()),
                .Value = ValueText(Stat.Base + (Stat.PerLevel * static_cast<f32>(Shown.Level - 1)), Stat.Percent),
                .Bonus = Bonus > 0.0f ? "+" + ValueText(Bonus, Stat.Percent) : std::string{},
                .Raised = Bonus > 0.0f,
            }
        );
    }
}

void DescribeGear(const Carried& Found, const HeroComponent& Hero, RosterResource& Shown) {
    Shown.Gears.clear();
    for (const HeroGearComponent& Gear : Found.Gears) {
        const HeroComponent* Holder = TryHolderOf(Found, Gear.Kind);
        Shown.Gears.push_back(
            RosterGearItem{
                .NameKey = std::format("hero_gear.{}", Gear.Kind.GetText()),
                .Picture = PictureOf("cards", Gear.Kind, ".jpg"),
                .Holder = Holder != nullptr ? PictureOf("heroes", Holder->Name, ".png") : std::string{},
                .Held = Holder != nullptr,
                .Current = Shown.Gears.size() == Shown.Gear,
            }
        );
    }
    const HeroGearComponent& Chosen = Found.Gears[Shown.Gear];
    const HeroComponent* Holder = TryHolderOf(Found, Chosen.Kind);
    Shown.GearNameKey = std::format("hero_gear.{}", Chosen.Kind.GetText());
    Shown.GearNoteKey = std::format("hero_gear.{}.note", Chosen.Kind.GetText());
    Shown.GearPicture = PictureOf("cards", Chosen.Kind, ".jpg");
    Shown.GearStatKey = std::format("stat.{}", Chosen.Stat.GetText());
    Shown.GearStat = "+" + ValueText(Chosen.Amount, Chosen.Percent);
    Shown.GearStars = StarItems(Chosen.Stars);
    Shown.GearEquipped = Holder == &Hero;
    Shown.GearTakenFromOther = Holder != nullptr && Holder != &Hero;
}

[[nodiscard]] RosterLinkItem LinkBetween(const HeroSkill& From, const HeroSkill& To) {
    const core::Vec2 Way = To.Place - From.Place;
    const core::Vec2 Middle = (From.Place + To.Place) * 0.5f;
    const f32 Length = glm::length(Way);
    return RosterLinkItem{
        .Left = std::format("{:.1f}px", Middle.x - (Length * 0.5f)),
        .Top = std::format("{:.1f}px", Middle.y),
        .Width = std::format("{:.1f}px", Length),
        .Turn = core::ToDegrees(core::Radians{std::atan2(Way.y, Way.x)}),
        .Lit = To.Level > 0,
    };
}

void DescribeSkills(const HeroComponent& Hero, RosterResource& Shown) {
    Shown.Skills.clear();
    Shown.Links.clear();
    for (const HeroSkill& Skill : Hero.Skills) {
        Shown.Skills.push_back(
            RosterSkillItem{
                .Left = std::format("{:.1f}px", Skill.Place.x),
                .Top = std::format("{:.1f}px", Skill.Place.y),
                .Icon = PictureOf("icons", Skill.Icon, ".png"),
                .Level = std::format("{}/{}", Skill.Level, Skill.MaxLevel),
                .Known = Skill.Level > 0,
                .Open = IsOpen(Hero, Skill),
                .Current = Shown.Skills.size() == Shown.Skill,
            }
        );
        if (const HeroSkill* Before = TrySkill(Hero, Skill.After)) {
            Shown.Links.push_back(LinkBetween(*Before, Skill));
        }
    }
    const HeroSkill& Chosen = Hero.Skills[Shown.Skill];
    Shown.SkillNameKey = std::format("skill.{}", Chosen.Name.GetText());
    Shown.SkillNoteKey = std::format("skill.{}.note", Chosen.Name.GetText());
    Shown.SkillIcon = PictureOf("icons", Chosen.Icon, ".png");
    Shown.SkillLevel = std::format("{} / {}", Chosen.Level, Chosen.MaxLevel);
    Shown.SkillPoints = Hero.SkillPoints;
    Shown.LearnRefused = !CanLearn(Hero, Chosen);
}

void DescribeLines(const HeroComponent& Hero, RosterResource& Shown) {
    Shown.Lines.clear();
    for (const HeroLine& Line : Hero.Lines) {
        Shown.Lines.push_back(
            RosterLineItem{
                .NameKey = std::format("line.{}", Line.Name.GetText()),
                .Current = Shown.Lines.size() == Shown.Line,
            }
        );
    }
    const HeroLine& Chosen = Hero.Lines[Shown.Line];
    Shown.LineKey = std::format("line.{}.{}", Hero.Name.GetText(), Chosen.Name.GetText());
    Shown.LineRatio = std::min(Shown.LineSec / std::max(Chosen.ReadSec, 0.01f), 1.0f);
}

[[nodiscard]] bool IsComplete(const Carried& Found, const RosterComponent& Roster) {
    return !Found.Heroes.empty() && !Found.Gears.empty() && !Roster.Tabs.empty() &&
        std::ranges::none_of(Found.Heroes, [](const HeroComponent* Hero) {
            return Hero->Skills.empty() || Hero->Lines.empty();
        });
}

void UpdateRoster(UpdateRosterWorld& World) {
    const world::EntityId Entity = World.Find<RosterComponent>();
    const Carried Found = CollectSorted(World);
    if (!Entity.IsValid() || !IsComplete(Found, World.Get<RosterComponent>(Entity))) {
        return;
    }
    RosterComponent& Roster = World.Get<RosterComponent>(Entity);
    RosterResource& Shown = World.GetResource<RosterResource>();
    if (Shown.HeroChanges == 0) {
        ShowHero(Found, Shown, 0);
    }
    ApplyActions(World, Found, Roster, Shown);
    const HeroComponent& Hero = *Found.Heroes[Shown.Hero];
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    FollowExperience(Shown, Hero, Roster.FillPerSec * DeltaSec);
    DescribeLists(Found, Roster, Shown);
    Shown.Open = World.GetResource<UiPagesResource>().Title == RosterPage;
    const bool Reading = Shown.Open && Shown.ShowsRecord;
    Shown.LineSec = Reading ? Shown.LineSec + DeltaSec : 0.0f;
    DescribeHero(Found, Roster, Hero, Shown);
    DescribeGear(Found, Hero, Shown);
    DescribeSkills(Hero, Shown);
    DescribeLines(Hero, Shown);
}

}  // namespace

const core::TypeDescriptor& HeroStat::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HeroStat>("UI showcase: a value of a hero")
            .Field("Name", &HeroStat::Name)
            .Describe("Its text is the key stat.<Name>, its picture icons/<Name>")
            .Field("Base", &HeroStat::Base)
            .Field("PerLevel", &HeroStat::PerLevel)
            .Field("Percent", &HeroStat::Percent)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& HeroSkill::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HeroSkill>("UI showcase: a skill in the tree")
            .Field("Name", &HeroSkill::Name)
            .Describe("Its texts are the keys skill.<Name> and skill.<Name>.note")
            .Field("Icon", &HeroSkill::Icon)
            .Describe("Picture icons/<Icon>")
            .Field("After", &HeroSkill::After)
            .Describe("The skill that has to be learned first; empty = open from the start")
            .Field("Place", &HeroSkill::Place)
            .Describe("Middle of its button in the tree, in pixels")
            .Field("Level", &HeroSkill::Level)
            .Field("MaxLevel", &HeroSkill::MaxLevel)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& HeroLine::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HeroLine>("UI showcase: a voice line and the face that goes with it")
            .Field("Name", &HeroLine::Name)
            .Describe("Its title is the key line.<Name>, its text line.<hero>.<Name>")
            .Field("ReadSec", &HeroLine::ReadSec)
            .Describe("Until the whole text is shown")
            .Field("Happy", &HeroLine::Happy)
            .Field("Relaxed", &HeroLine::Relaxed)
            .Field("Sad", &HeroLine::Sad)
            .Field("Surprised", &HeroLine::Surprised)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& HeroComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HeroComponent>("UI showcase: a hero of the character window")
            .Field("Order", &HeroComponent::Order)
            .Describe("Place in the list, from 0")
            .Field("Name", &HeroComponent::Name)
            .Describe("Its texts are the keys hero.<Name> and hero.<Name>.title, its picture heroes/<Name>")
            .Field("Path", &HeroComponent::Path)
            .Describe("Its text is the key path.<Path>, its picture icons/<Path>")
            .Field("Element", &HeroComponent::Element)
            .Describe("Its text is the key element.<Element>, its picture icons/<Element>")
            .Field("Stars", &HeroComponent::Stars)
            .Field("Level", &HeroComponent::Level)
            .Field("MaxLevel", &HeroComponent::MaxLevel)
            .Field("Experience", &HeroComponent::Experience)
            .Describe("Of what the next level takes, 0 to 1")
            .Field("Stats", &HeroComponent::Stats)
            .Field("SkillPoints", &HeroComponent::SkillPoints)
            .Field("Skills", &HeroComponent::Skills)
            .Field("Gear", &HeroComponent::Gear)
            .Describe("The Kind of the HeroGear it holds")
            .Field("Lines", &HeroComponent::Lines)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& HeroGearComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HeroGearComponent>("UI showcase: gear that a hero can hold")
            .Field("Order", &HeroGearComponent::Order)
            .Field("Kind", &HeroGearComponent::Kind)
            .Describe("Its texts are the keys hero_gear.<Kind> and hero_gear.<Kind>.note, its picture cards/<Kind>")
            .Field("Stars", &HeroGearComponent::Stars)
            .Field("Stat", &HeroGearComponent::Stat)
            .Describe("The value it raises")
            .Field("Amount", &HeroGearComponent::Amount)
            .Describe("Added to that value")
            .Field("Percent", &HeroGearComponent::Percent)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterComponent>("UI showcase: what all heroes of the character window share")
            .Field("Tabs", &RosterComponent::Tabs)
            .Describe("stats, gear, skills or record, in the order of the buttons")
            .Field("Materials", &RosterComponent::Materials)
            .Describe("For levels")
            .Field("MaterialsPerPress", &RosterComponent::MaterialsPerPress)
            .Field("ExperiencePerMaterial", &RosterComponent::ExperiencePerMaterial)
            .Describe("Of a level")
            .Field("FillPerSec", &RosterComponent::FillPerSec)
            .Describe("How fast the bar follows the experience")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterHeroItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<RosterHeroItem>("UI showcase: a hero in the list")
                                                       .Field("Portrait", &RosterHeroItem::Portrait)
                                                       .Field("NameKey", &RosterHeroItem::NameKey)
                                                       .Field("Current", &RosterHeroItem::Current)
                                                       .Field("Other", &RosterHeroItem::Other)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterTabItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<RosterTabItem>("UI showcase: a tab")
                                                       .Field("NameKey", &RosterTabItem::NameKey)
                                                       .Field("Current", &RosterTabItem::Current)
                                                       .Field("Other", &RosterTabItem::Other)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterStatItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterStatItem>("UI showcase: a value with what the gear adds")
            .Field("NameKey", &RosterStatItem::NameKey)
            .Field("Value", &RosterStatItem::Value)
            .Field("Bonus", &RosterStatItem::Bonus)
            .Field("Raised", &RosterStatItem::Raised)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterStarItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterStarItem>("UI showcase: a star").Field("Lit", &RosterStarItem::Lit).Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterGearItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterGearItem>("UI showcase: a piece of gear in the list")
            .Field("NameKey", &RosterGearItem::NameKey)
            .Field("Picture", &RosterGearItem::Picture)
            .Field("Holder", &RosterGearItem::Holder)
            .Describe("Picture of the hero that holds it")
            .Field("Held", &RosterGearItem::Held)
            .Field("Current", &RosterGearItem::Current)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterSkillItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterSkillItem>("UI showcase: a skill in the tree, as the screen places it")
            .Field("Left", &RosterSkillItem::Left)
            .Field("Top", &RosterSkillItem::Top)
            .Field("Icon", &RosterSkillItem::Icon)
            .Field("Level", &RosterSkillItem::Level)
            .Field("Known", &RosterSkillItem::Known)
            .Field("Open", &RosterSkillItem::Open)
            .Field("Current", &RosterSkillItem::Current)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterLinkItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterLinkItem>("UI showcase: the line from a skill to the one that opens it")
            .Field("Left", &RosterLinkItem::Left)
            .Field("Top", &RosterLinkItem::Top)
            .Field("Width", &RosterLinkItem::Width)
            .Field("Turn", &RosterLinkItem::Turn)
            .Field("Lit", &RosterLinkItem::Lit)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterLineItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterLineItem>("UI showcase: a voice line in the list")
            .Field("NameKey", &RosterLineItem::NameKey)
            .Field("Current", &RosterLineItem::Current)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RosterResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RosterResource>("UI showcase: the hero that the character window shows")
            .Field("Open", &RosterResource::Open)
            .Describe("The character window is the page on the screen")
            .Field("Hero", &RosterResource::Hero)
            .ReadOnlyNotSaved()
            .Field("Tab", &RosterResource::Tab)
            .ReadOnlyNotSaved()
            .Field("Skill", &RosterResource::Skill)
            .ReadOnlyNotSaved()
            .Field("Gear", &RosterResource::Gear)
            .ReadOnlyNotSaved()
            .Field("Line", &RosterResource::Line)
            .ReadOnlyNotSaved()
            .Field("LineSec", &RosterResource::LineSec)
            .ReadOnlyNotSaved()
            .Field("Turn", &RosterResource::Turn)
            .Describe("Of the hero on the stage")
            .ReadOnlyNotSaved()
            .Field("TabName", &RosterResource::TabName)
            .ReadOnlyNotSaved()
            .Field("ShowsStats", &RosterResource::ShowsStats)
            .ReadOnlyNotSaved()
            .Field("ShowsGear", &RosterResource::ShowsGear)
            .ReadOnlyNotSaved()
            .Field("ShowsSkills", &RosterResource::ShowsSkills)
            .ReadOnlyNotSaved()
            .Field("ShowsRecord", &RosterResource::ShowsRecord)
            .ReadOnlyNotSaved()
            .Field("Heroes", &RosterResource::Heroes)
            .ReadOnlyNotSaved()
            .Field("Tabs", &RosterResource::Tabs)
            .ReadOnlyNotSaved()
            .Field("NameKey", &RosterResource::NameKey)
            .ReadOnlyNotSaved()
            .Field("TitleKey", &RosterResource::TitleKey)
            .Field("LatinKey", &RosterResource::LatinKey)
            .Field("QuoteKey", &RosterResource::QuoteKey)
            .ReadOnlyNotSaved()
            .Field("PathKey", &RosterResource::PathKey)
            .ReadOnlyNotSaved()
            .ReadOnlyNotSaved()
            .Field("ElementKey", &RosterResource::ElementKey)
            .ReadOnlyNotSaved()
            .Field("ElementSeal", &RosterResource::ElementSeal)
            .ReadOnlyNotSaved()
            .Field("Stars", &RosterResource::Stars)
            .ReadOnlyNotSaved()
            .Field("Level", &RosterResource::Level)
            .ReadOnlyNotSaved()
            .Field("MaxLevel", &RosterResource::MaxLevel)
            .ReadOnlyNotSaved()
            .Field("ExperienceShown", &RosterResource::ExperienceShown)
            .Describe("Follows the experience of the hero")
            .ReadOnlyNotSaved()
            .Field("ExperienceFill", &RosterResource::ExperienceFill)
            .ReadOnlyNotSaved()
            .Field("AddedFill", &RosterResource::AddedFill)
            .ReadOnlyNotSaved()
            .Field("Stats", &RosterResource::Stats)
            .ReadOnlyNotSaved()
            .Field("Materials", &RosterResource::Materials)
            .ReadOnlyNotSaved()
            .Field("Cost", &RosterResource::Cost)
            .ReadOnlyNotSaved()
            .Field("LevelUpRefused", &RosterResource::LevelUpRefused)
            .ReadOnlyNotSaved()
            .Field("Gears", &RosterResource::Gears)
            .ReadOnlyNotSaved()
            .Field("GearNameKey", &RosterResource::GearNameKey)
            .ReadOnlyNotSaved()
            .Field("GearNoteKey", &RosterResource::GearNoteKey)
            .ReadOnlyNotSaved()
            .Field("GearPicture", &RosterResource::GearPicture)
            .ReadOnlyNotSaved()
            .Field("GearStatKey", &RosterResource::GearStatKey)
            .ReadOnlyNotSaved()
            .Field("GearStat", &RosterResource::GearStat)
            .ReadOnlyNotSaved()
            .Field("GearStars", &RosterResource::GearStars)
            .ReadOnlyNotSaved()
            .Field("GearEquipped", &RosterResource::GearEquipped)
            .ReadOnlyNotSaved()
            .Field("GearTakenFromOther", &RosterResource::GearTakenFromOther)
            .ReadOnlyNotSaved()
            .Field("Skills", &RosterResource::Skills)
            .ReadOnlyNotSaved()
            .Field("Links", &RosterResource::Links)
            .ReadOnlyNotSaved()
            .Field("SkillNameKey", &RosterResource::SkillNameKey)
            .ReadOnlyNotSaved()
            .Field("SkillNoteKey", &RosterResource::SkillNoteKey)
            .ReadOnlyNotSaved()
            .Field("SkillIcon", &RosterResource::SkillIcon)
            .ReadOnlyNotSaved()
            .Field("SkillLevel", &RosterResource::SkillLevel)
            .ReadOnlyNotSaved()
            .Field("SkillPoints", &RosterResource::SkillPoints)
            .ReadOnlyNotSaved()
            .Field("LearnRefused", &RosterResource::LearnRefused)
            .ReadOnlyNotSaved()
            .Field("Lines", &RosterResource::Lines)
            .ReadOnlyNotSaved()
            .Field("LineKey", &RosterResource::LineKey)
            .ReadOnlyNotSaved()
            .Field("LineRatio", &RosterResource::LineRatio)
            .Describe("How much of the text is shown")
            .ReadOnlyNotSaved()
            .Field("HeroChanges", &RosterResource::HeroChanges)
            .ReadOnlyNotSaved()
            .Field("TabChanges", &RosterResource::TabChanges)
            .ReadOnlyNotSaved()
            .Field("LevelUps", &RosterResource::LevelUps)
            .ReadOnlyNotSaved()
            .Field("Learned", &RosterResource::Learned)
            .ReadOnlyNotSaved()
            .Field("GearChanges", &RosterResource::GearChanges)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterRosterComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<RosterComponent>();
    Components.RegisterComponent<HeroComponent>();
    Components.RegisterComponent<HeroGearComponent>();
    Components.RegisterGameResource<RosterResource>();
    for (const core::StringId Action :
         {HeroAction,
          TabAction,
          LevelAction,
          GearAction,
          EquipAction,
          SkillAction,
          LearnAction,
          LineAction,
          TurnAction}) {
        Components.RegisterUiAction(Action.GetText());
    }
}

void RegisterRosterSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.update_roster", .Stage = world::SystemStage::Gameplay, .After = {"showcase.turn_page"}},
        UpdateRoster
    );
}

}  // namespace plana::games::showcase
