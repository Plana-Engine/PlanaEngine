#include "plana/games/showcase/ui_showcase/Workbench.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId BenchPage = "workbench"_id;
constexpr core::StringId SelectAction = "ui_showcase.select_part"_id;
constexpr core::StringId BuildAction = "ui_showcase.build_part"_id;
constexpr core::StringId PreviousKey = "previous_item"_id;
constexpr core::StringId NextKey = "next_item"_id;
constexpr core::StringId BuildKey = "build_part"_id;
constexpr core::StringId StartOverKey = "start_over"_id;

using UpdateWorkbenchWorld = gameplay::GameWorld<
    world::Reads<
        gameplay::UiActionMessage,
        gameplay::PlayerComponent,
        gameplay::PlayerInputs,
        UiPagesResource,
        world::FixedTime>,
    world::Writes<WorkbenchResource, WorkbenchComponent>>;
using LightBenchWorld = gameplay::GameWorld<
    world::Reads<WorkbenchComponent, BenchLightComponent, world::FixedTime>,
    world::Writes<world::PointLightComponent>>;
using FilmBenchWorld = gameplay::GameWorld<
    world::Reads<WorkbenchComponent, WorkbenchResource, UiPagesResource, world::FixedTime>,
    world::Writes<BenchCameraComponent, world::TransformComponent, world::DepthOfFieldComponent>>;

struct BenchKeys {
    i32 Step = 0;
    bool BuildHeld = false;
    bool StartOver = false;
};

BenchKeys ReadKeys(UpdateWorkbenchWorld& World) {
    BenchKeys Keys;
    const gameplay::PlayerInputs& Inputs = World.GetResource<gameplay::PlayerInputs>();
    World.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
        const platform::ResolvedInputActions& Input = Inputs.ForPlayer(Player);
        Keys.Step += Input.WasActionPressed(NextKey) ? 1 : 0;
        Keys.Step -= Input.WasActionPressed(PreviousKey) ? 1 : 0;
        Keys.StartOver = Keys.StartOver || Input.WasActionPressed(StartOverKey);
        Keys.BuildHeld = Keys.BuildHeld || Input.IsActionDown(BuildKey);
    });
    return Keys;
}

void Select(WorkbenchResource& Shown, u32 Part) {
    if (Part != Shown.Selected) {
        Shown.Selected = Part;
        ++Shown.Selections;
        Shown.BuildingByClick = false;
        Shown.HeldSec = 0.0f;
    }
}

[[nodiscard]] bool CanBuild(const WorkbenchComponent& Bench, const BenchPart& Part) {
    return !Part.Built && Bench.Scrap >= Part.Cost;
}

void StartOver(WorkbenchComponent& Bench) {
    for (BenchPart& Part : Bench.Parts) {
        if (Part.Built) {
            Part.Built = false;
            Bench.Scrap += Part.Cost;
        }
    }
}

void ApplyInput(
    UpdateWorkbenchWorld& World,
    WorkbenchComponent& Bench,
    WorkbenchResource& Shown,
    const BenchKeys& Keys
) {
    const auto Count = static_cast<i32>(Bench.Parts.size());
    if (Keys.StartOver) {
        StartOver(Bench);
    }
    Select(Shown, static_cast<u32>((static_cast<i32>(Shown.Selected) + Keys.Step + Count) % Count));
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == SelectAction && Message.Item && *Message.Item < Bench.Parts.size()) {
            Select(Shown, *Message.Item);
        } else if (Message.Action == BuildAction) {
            Shown.BuildingByClick = CanBuild(Bench, Bench.Parts[Shown.Selected]);
        }
    }
}

// The key has to be let go between two parts, so one long hold never builds twice.
void Build(WorkbenchComponent& Bench, WorkbenchResource& Shown, bool Held, f32 DeltaSec) {
    BenchPart& Part = Bench.Parts[Shown.Selected];
    Shown.WaitForRelease = Shown.WaitForRelease && Held;
    const bool Building = CanBuild(Bench, Part) && !Shown.WaitForRelease && (Held || Shown.BuildingByClick);
    Shown.HeldSec = Building ? Shown.HeldSec + DeltaSec : 0.0f;
    if (Building && Shown.HeldSec >= Bench.BuildSec) {
        Part.Built = true;
        Bench.Scrap -= Part.Cost;
        ++Shown.Builds;
        Shown.HeldSec = 0.0f;
        Shown.BuildingByClick = false;
        Shown.WaitForRelease = Held;
    }
}

[[nodiscard]] f32 ValueNow(const WorkbenchComponent& Bench, const BenchStat& Stat) {
    f32 Value = Stat.Value;
    for (const BenchPart& Part : Bench.Parts) {
        Value += Part.Built && Part.Stat == Stat.Name ? Part.Amount : 0.0f;
    }
    return Value;
}

void DescribeStats(WorkbenchResource& Shown, const WorkbenchComponent& Bench) {
    const BenchPart& Chosen = Bench.Parts[Shown.Selected];
    Shown.Stats.clear();
    for (const BenchStat& Stat : Bench.Stats) {
        const f32 Now = ValueNow(Bench, Stat);
        const bool Grows = !Chosen.Built && Chosen.Stat == Stat.Name;
        Shown.Stats.push_back(
            BenchStatItem{
                .NameKey = std::format("stat.{}", Stat.Name.GetText()),
                .Fill = std::format("{:.1f}%", 100.0f * Now),
                .AfterFill = std::format("{:.1f}%", 100.0f * (Now + (Grows ? Chosen.Amount : 0.0f))),
                .Grows = Grows,
            }
        );
    }
}

void DescribeBench(WorkbenchResource& Shown, const WorkbenchComponent& Bench) {
    const BenchPart& Chosen = Bench.Parts[Shown.Selected];
    Shown.Parts.clear();
    for (const BenchPart& Part : Bench.Parts) {
        Shown.Parts.push_back(
            BenchPartItem{
                .NameKey = std::format("bench.{}", Part.Name.GetText()),
                .Cost = std::format("{}", Part.Cost),
                .Built = Part.Built,
                .ForSale = !Part.Built,
                .Current = &Part == &Chosen,
            }
        );
    }
    DescribeStats(Shown, Bench);
    Shown.NameKey = std::format("bench.{}", Chosen.Name.GetText());
    Shown.NoteKey = std::format("bench.{}.note", Chosen.Name.GetText());
    Shown.Scrap = Bench.Scrap;
    Shown.Cost = std::format("{}", Chosen.Cost);
    Shown.Built = Chosen.Built;
    Shown.CanBuild = CanBuild(Bench, Chosen);
    Shown.Short = !Chosen.Built && !Shown.CanBuild;
    const f32 TurnDeg = 360.0f * std::min(Shown.HeldSec / std::max(Bench.BuildSec, 0.01f), 1.0f);
    Shown.RingRight = core::Degrees{std::min(TurnDeg, 180.0f)};
    Shown.RingLeft = core::Degrees{std::max(TurnDeg - 180.0f, 0.0f)};
}

void UpdateWorkbench(UpdateWorkbenchWorld& World) {
    const world::EntityId Entity = World.Find<WorkbenchComponent>();
    if (!Entity.IsValid() || World.Get<WorkbenchComponent>(Entity).Parts.empty()) {
        return;
    }
    WorkbenchComponent& Bench = World.Get<WorkbenchComponent>(Entity);
    WorkbenchResource& Shown = World.GetResource<WorkbenchResource>();
    if (World.GetResource<UiPagesResource>().Title == BenchPage) {
        const BenchKeys Keys = ReadKeys(World);
        ApplyInput(World, Bench, Shown, Keys);
        Build(Bench, Shown, Keys.BuildHeld, World.GetResource<world::FixedTime>().DeltaSec);
    }
    DescribeBench(Shown, Bench);
}

[[nodiscard]] f32 FollowRatio(f32 PerSec, f32 DeltaSec) {
    return 1.0f - std::exp(-PerSec * DeltaSec);
}

void LightBench(LightBenchWorld& World) {
    const world::EntityId Entity = World.Find<WorkbenchComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    f32 Scale = 1.0f;
    for (const BenchPart& Part : World.Get<WorkbenchComponent>(Entity).Parts) {
        Scale *= Part.Built ? Part.LightScale : 1.0f;
    }
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<BenchLightComponent, world::PointLightComponent>(
        [&](world::EntityId /*Entity*/, const BenchLightComponent& Light, world::PointLightComponent& Point) {
            const f32 Goal = Light.IntensityLm * Scale;
            Point.IntensityLm += (Goal - Point.IntensityLm) * FollowRatio(Light.FollowPerSec, DeltaSec);
        }
    );
}

// Looks at the chosen part from its own side, and keeps it off the middle so that the text has room.
void FilmBench(FilmBenchWorld& World) {
    const world::EntityId Entity = World.Find<WorkbenchComponent, world::TransformComponent>();
    const world::EntityId Camera =
        World.Find<BenchCameraComponent, world::TransformComponent, world::DepthOfFieldComponent>();
    if (!Entity.IsValid() || !Camera.IsValid()) {
        return;
    }
    const std::vector<BenchPart>& Parts = World.Get<WorkbenchComponent>(Entity).Parts;
    const u32 Selected = World.GetResource<WorkbenchResource>().Selected;
    BenchCameraComponent& Film = World.Get<BenchCameraComponent>(Camera);
    if (Selected >= Parts.size()) {
        return;
    }
    const BenchPart& Part = Parts[Selected];
    const core::Quat Turn = glm::angleAxis(core::ToRadians(Part.Yaw).Value, core::Axis::Up) *
        glm::angleAxis(core::ToRadians(Part.Pitch).Value, core::Axis::Right);
    const core::Vec3 Side = Turn * core::Axis::Right * (Film.SideRatio * Part.DistanceM);
    const core::Vec3 Back = Turn * core::Axis::Forward * -Part.DistanceM;
    const core::WorldPosition64 Goal =
        World.Get<world::TransformComponent>(Entity).Position.Translated((core::Axis::Up * Part.HeightM) - Side + Back);
    const bool Shown = World.GetResource<UiPagesResource>().Title == BenchPage;
    const f32 Ratio =
        Film.Placed && Shown ? FollowRatio(Film.FollowPerSec, World.GetResource<world::FixedTime>().DeltaSec) : 1.0f;
    world::TransformComponent Eye = World.Get<world::TransformComponent>(Camera);
    Eye.Position = Eye.Position.Translated(core::Vec3{Goal.OffsetFrom(Eye.Position)} * Ratio);
    Eye.Rotation = glm::slerp(Eye.Rotation, Turn, Ratio);
    World.Set(Camera, Eye);
    f32& FocusM = World.Get<world::DepthOfFieldComponent>(Camera).FocusDistanceM;
    FocusM += (Part.DistanceM - FocusM) * Ratio;
    Film.Placed = true;
}

}  // namespace

const core::TypeDescriptor& BenchStat::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BenchStat>("UI showcase: a value of the thing on the bench")
            .Field("Name", &BenchStat::Name)
            .Describe("Its text is the key stat.<Name>")
            .Field("Value", &BenchStat::Value)
            .Describe("Without any part, 0 to 1")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BenchPart::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BenchPart>("UI showcase: a part that can be built")
            .Field("Name", &BenchPart::Name)
            .Describe("Its texts are the keys bench.<Name> and bench.<Name>.note")
            .Field("Cost", &BenchPart::Cost)
            .Describe("In scrap")
            .Field("Stat", &BenchPart::Stat)
            .Field("Amount", &BenchPart::Amount)
            .Describe("Added to the value")
            .Field("LightScale", &BenchPart::LightScale)
            .Describe("How much stronger the light gets")
            .Field("HeightM", &BenchPart::HeightM)
            .Describe("Where the camera looks, over the origin of the thing")
            .Field("DistanceM", &BenchPart::DistanceM)
            .Field("Yaw", &BenchPart::Yaw)
            .Field("Pitch", &BenchPart::Pitch)
            .Field("Built", &BenchPart::Built)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& WorkbenchComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WorkbenchComponent>("UI showcase: a thing on the bench and the parts it can get")
            .Requires<world::TransformComponent>()
            .Field("Scrap", &WorkbenchComponent::Scrap)
            .Field("BuildSec", &WorkbenchComponent::BuildSec)
            .Describe("How long the key is held")
            .Field("Stats", &WorkbenchComponent::Stats)
            .Field("Parts", &WorkbenchComponent::Parts)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BenchLightComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BenchLightComponent>("UI showcase: a light that grows with the parts that are built")
            .Requires<world::PointLightComponent>()
            .Field("IntensityLm", &BenchLightComponent::IntensityLm)
            .Describe("Without any part")
            .Field("FollowPerSec", &BenchLightComponent::FollowPerSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BenchCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BenchCameraComponent>("UI showcase: a camera that moves to the chosen part")
            .Requires<world::CameraComponent>()
            .Field("SideRatio", &BenchCameraComponent::SideRatio)
            .Describe("How far right of the middle the part is, for each meter of distance")
            .Field("FollowPerSec", &BenchCameraComponent::FollowPerSec)
            .Field("Placed", &BenchCameraComponent::Placed)
            .Describe("The first time it does not travel")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BenchPartItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<BenchPartItem>("UI showcase: a part in the list")
                                                       .Field("NameKey", &BenchPartItem::NameKey)
                                                       .Field("Cost", &BenchPartItem::Cost)
                                                       .Field("Built", &BenchPartItem::Built)
                                                       .Field("ForSale", &BenchPartItem::ForSale)
                                                       .Field("Current", &BenchPartItem::Current)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& BenchStatItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BenchStatItem>("UI showcase: a value and what the chosen part adds")
            .Field("NameKey", &BenchStatItem::NameKey)
            .Field("Fill", &BenchStatItem::Fill)
            .Field("AfterFill", &BenchStatItem::AfterFill)
            .Field("Grows", &BenchStatItem::Grows)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& WorkbenchResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WorkbenchResource>("UI showcase: the bench as its screen shows it")
            .Field("Selected", &WorkbenchResource::Selected)
            .ReadOnlyNotSaved()
            .Field("HeldSec", &WorkbenchResource::HeldSec)
            .ReadOnlyNotSaved()
            .Field("BuildingByClick", &WorkbenchResource::BuildingByClick)
            .Describe("A click builds without holding")
            .ReadOnlyNotSaved()
            .Field("WaitForRelease", &WorkbenchResource::WaitForRelease)
            .ReadOnlyNotSaved()
            .Field("Parts", &WorkbenchResource::Parts)
            .ReadOnlyNotSaved()
            .Field("Stats", &WorkbenchResource::Stats)
            .ReadOnlyNotSaved()
            .Field("NameKey", &WorkbenchResource::NameKey)
            .ReadOnlyNotSaved()
            .Field("NoteKey", &WorkbenchResource::NoteKey)
            .ReadOnlyNotSaved()
            .Field("Scrap", &WorkbenchResource::Scrap)
            .ReadOnlyNotSaved()
            .Field("Cost", &WorkbenchResource::Cost)
            .ReadOnlyNotSaved()
            .Field("CanBuild", &WorkbenchResource::CanBuild)
            .ReadOnlyNotSaved()
            .Field("Built", &WorkbenchResource::Built)
            .ReadOnlyNotSaved()
            .Field("Short", &WorkbenchResource::Short)
            .ReadOnlyNotSaved()
            .Field("RingRight", &WorkbenchResource::RingRight)
            .Describe("How far the right half of the ring has turned, then RingLeft the left half")
            .ReadOnlyNotSaved()
            .Field("RingLeft", &WorkbenchResource::RingLeft)
            .ReadOnlyNotSaved()
            .Field("Selections", &WorkbenchResource::Selections)
            .ReadOnlyNotSaved()
            .Field("Builds", &WorkbenchResource::Builds)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterWorkbenchComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<WorkbenchComponent>();
    Components.RegisterComponent<BenchLightComponent>();
    Components.RegisterComponent<BenchCameraComponent>();
    Components.RegisterGameResource<WorkbenchResource>();
    Components.RegisterUiAction(SelectAction.GetText());
    Components.RegisterUiAction(BuildAction.GetText());
}

void RegisterWorkbenchSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.update_workbench", .Stage = world::SystemStage::Gameplay, .After = {"showcase.turn_page"}},
        UpdateWorkbench
    );
    Systems.Add({.Name = "showcase.light_bench", .Stage = world::SystemStage::Gameplay}, LightBench);
    Systems.Add(
        {.Name = "showcase.film_bench",
         .Stage = world::SystemStage::Gameplay,
         .After = {"gameplay.camera_rig", "showcase.update_scan"}},
        FilmBench
    );
}

}  // namespace plana::games::showcase
