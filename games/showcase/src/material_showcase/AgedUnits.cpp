#include "plana/games/showcase/material_showcase/AgedUnits.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/material_showcase/UnitCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId ChooseUnitAction = "material_showcase.choose_unit"_id;
constexpr core::StringId ChooseViewAction = "material_showcase.choose_view"_id;
constexpr core::StringId WetnessAction = "material_showcase.set_wetness"_id;
constexpr core::StringId DirtAction = "material_showcase.set_dirt"_id;
constexpr core::StringId WearAction = "material_showcase.set_wear"_id;
constexpr core::StringId ResetAction = "material_showcase.reset_unit"_id;

using ChooseUnitWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, UnitCameraComponent, world::TransformComponent>,
    world::Writes<AgedUnitsResource, AgedUnitComponent>>;
using AgeUnitsWorld = gameplay::GameWorld<
    world::Reads<world::ChildOfComponent, world::FixedTime>,
    world::Writes<AgedUnitComponent, world::MaterialOverrideComponent>>;

std::vector<world::EntityId> SortedUnits(ChooseUnitWorld& World) {
    std::vector<world::EntityId> Units;
    World.Each<AgedUnitComponent, world::TransformComponent>(
        [&](world::EntityId Entity, const AgedUnitComponent& /*Unit*/, const world::TransformComponent& /*Place*/) {
            Units.push_back(Entity);
        }
    );
    std::ranges::sort(Units, {}, [&](world::EntityId Entity) {
        return World.Get<AgedUnitComponent>(Entity).Order;
    });
    return Units;
}

void ApplyAction(AgedUnitsResource& Shown, AgedUnitComponent& Chosen, const gameplay::UiActionMessage& Message) {
    if (Message.Action == ChooseUnitAction && Message.Item && *Message.Item < Shown.Units.size()) {
        Shown.Unit = *Message.Item;
        Shown.View = std::max(Shown.View, 1u);
        ++Shown.Changes;
    } else if (Message.Action == ChooseViewAction && Message.Item && *Message.Item < Shown.Views.size()) {
        Shown.View = *Message.Item;
        ++Shown.Changes;
    } else if (Message.Action == WetnessAction) {
        Chosen.Goal.x = 0.01f * Message.Input;
    } else if (Message.Action == DirtAction) {
        Chosen.Goal.y = 0.01f * Message.Input;
    } else if (Message.Action == WearAction) {
        Chosen.Goal.z = 0.01f * Message.Input;
    } else if (Message.Action == ResetAction) {
        Chosen.Goal = Chosen.Aging;
    }
}

void DescribeUnits(
    ChooseUnitWorld& World,
    AgedUnitsResource& Shown,
    const std::vector<world::EntityId>& Units,
    const std::vector<UnitView>& Views
) {
    Shown.ShowsRow = Shown.View == 0;
    Shown.ShowsUnit = !Shown.ShowsRow;
    Shown.Units.clear();
    for (const world::EntityId Entity : Units) {
        const AgedUnitComponent& Unit = World.Get<AgedUnitComponent>(Entity);
        const bool Current = Shown.ShowsUnit && Shown.Units.size() == Shown.Unit;
        Shown.Units.push_back(
            AgedUnitItem{
                .NameKey = std::format("aged_unit.{}", Unit.Name.GetText()),
                .LabelPosition = World.Get<world::TransformComponent>(Entity).Position.Translated(Unit.LabelOffsetM),
                .Current = Current,
            }
        );
    }
    Shown.Views.clear();
    for (const UnitView& View : Views) {
        Shown.Views.push_back(
            UnitViewItem{
                .NameKey = std::format("unit_view.{}", View.Name.GetText()),
                .Current = Shown.Views.size() == Shown.View,
            }
        );
    }
    const AgedUnitComponent& Chosen = World.Get<AgedUnitComponent>(Units[Shown.Unit]);
    Shown.TitleKey = Shown.ShowsRow ? "material_showcase.row_title" : Shown.Units[Shown.Unit].NameKey;
    Shown.NoteKey = std::format("{}.note", Shown.TitleKey);
    Shown.Wetness = std::round(100.0f * Chosen.Goal.x);
    Shown.Dirt = std::round(100.0f * Chosen.Goal.y);
    Shown.Wear = std::round(100.0f * Chosen.Goal.z);
}

void ChooseUnit(ChooseUnitWorld& World) {
    const world::EntityId Camera = World.Find<UnitCameraComponent>();
    const std::vector<world::EntityId> Units = SortedUnits(World);
    if (!Camera.IsValid() || Units.empty()) {
        return;
    }
    for (const world::EntityId Entity : Units) {
        AgedUnitComponent& Unit = World.Get<AgedUnitComponent>(Entity);
        if (!Unit.Placed) {
            Unit.Goal = Unit.Aging;
            Unit.Shown = Unit.Aging;
            Unit.Placed = true;
        }
    }
    AgedUnitsResource& Shown = World.GetResource<AgedUnitsResource>();
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        ApplyAction(Shown, World.Get<AgedUnitComponent>(Units[Shown.Unit]), Message);
    }
    DescribeUnits(World, Shown, Units, World.Get<UnitCameraComponent>(Camera).Views);
}

void AgeUnits(AgeUnitsWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<AgedUnitComponent>([&](world::EntityId /*Entity*/, AgedUnitComponent& Unit) {
        Unit.Shown += (Unit.Goal - Unit.Shown) * (1.0f - std::exp(-Unit.FollowPerSec * DeltaSec));
    });
    World.Each<world::ChildOfComponent, world::MaterialOverrideComponent>(
        [&](world::EntityId /*Entity*/,
            const world::ChildOfComponent& ChildOf,
            world::MaterialOverrideComponent& Material) {
            const world::EntityId Parent = World.Resolve(ChildOf.Parent);
            if (const AgedUnitComponent* Unit = World.TryGet<AgedUnitComponent>(Parent); Unit != nullptr) {
                Material.ShaderParams = core::Vec4{Unit->Shown, Material.ShaderParams.w};
            }
        }
    );
}

}  // namespace

const core::TypeDescriptor& AgedUnitComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AgedUnitComponent>("Material showcase: ages the layered materials of its children")
            .Requires<world::TransformComponent>()
            .Field("Order", &AgedUnitComponent::Order)
            .Describe("Place in the row, from 0")
            .Field("Name", &AgedUnitComponent::Name)
            .Describe("Its texts are the keys aged_unit.<Name> and .note")
            .Field("LabelOffsetM", &AgedUnitComponent::LabelOffsetM)
            .Field("Aging", &AgedUnitComponent::Aging)
            .Describe("x wetness, y dirt, z wear, each 0 to 1, that the unit starts with")
            .Field("FollowPerSec", &AgedUnitComponent::FollowPerSec)
            .Describe("How fast the surfaces follow the sliders")
            .Field("Placed", &AgedUnitComponent::Placed)
            .Transient()
            .Field("Goal", &AgedUnitComponent::Goal)
            .Transient()
            .Field("Shown", &AgedUnitComponent::Shown)
            .Transient()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& AgedUnitItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<AgedUnitItem>("Material showcase: a unit to pick")
                                                       .Field("NameKey", &AgedUnitItem::NameKey)
                                                       .Field("LabelPosition", &AgedUnitItem::LabelPosition)
                                                       .Field("Current", &AgedUnitItem::Current)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& UnitViewItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<UnitViewItem>("Material showcase: a view to pick")
                                                       .Field("NameKey", &UnitViewItem::NameKey)
                                                       .Field("Current", &UnitViewItem::Current)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& AgedUnitsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AgedUnitsResource>("Material showcase: the chosen unit and view")
            .Field("Unit", &AgedUnitsResource::Unit)
            .ReadOnlyNotSaved()
            .Field("View", &AgedUnitsResource::View)
            .Describe("0 shows the whole row")
            .ReadOnlyNotSaved()
            .Field("ShowsRow", &AgedUnitsResource::ShowsRow)
            .ReadOnlyNotSaved()
            .Field("ShowsUnit", &AgedUnitsResource::ShowsUnit)
            .ReadOnlyNotSaved()
            .Field("Changes", &AgedUnitsResource::Changes)
            .Describe("How often a unit or a view was picked; plays the title again")
            .ReadOnlyNotSaved()
            .Field("TitleKey", &AgedUnitsResource::TitleKey)
            .ReadOnlyNotSaved()
            .Field("NoteKey", &AgedUnitsResource::NoteKey)
            .ReadOnlyNotSaved()
            .Field("Wetness", &AgedUnitsResource::Wetness)
            .Describe("0 to 100")
            .ReadOnlyNotSaved()
            .Field("Dirt", &AgedUnitsResource::Dirt)
            .Describe("0 to 100")
            .ReadOnlyNotSaved()
            .Field("Wear", &AgedUnitsResource::Wear)
            .Describe("0 to 100")
            .ReadOnlyNotSaved()
            .Field("Units", &AgedUnitsResource::Units)
            .ReadOnlyNotSaved()
            .Field("Views", &AgedUnitsResource::Views)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterAgedUnitsComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<AgedUnitComponent>();
    Components.RegisterGameResource<AgedUnitsResource>();
    Components.RegisterUiAction(ChooseUnitAction.GetText());
    Components.RegisterUiAction(ChooseViewAction.GetText());
    Components.RegisterUiAction(WetnessAction.GetText());
    Components.RegisterUiAction(DirtAction.GetText());
    Components.RegisterUiAction(WearAction.GetText());
    Components.RegisterUiAction(ResetAction.GetText());
}

void RegisterAgedUnitsSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.choose_unit", .Stage = world::SystemStage::Gameplay}, ChooseUnit);
    Systems.Add(
        {.Name = "showcase.age_units", .Stage = world::SystemStage::Gameplay, .After = {"showcase.choose_unit"}},
        AgeUnits
    );
}

}  // namespace plana::games::showcase
