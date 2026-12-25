#include "plana/games/showcase/ui_showcase/Bag.h"

#include <algorithm>
#include <format>
#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/world/Components.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId SelectAction = "ui_showcase.select_item"_id;

using UpdateBagWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, BagItemComponent, BagComponent, world::TransformComponent>,
    world::Writes<BagResource>>;

struct CarriedThing {
    BagItemComponent Item;
    core::WorldPosition64 Position{};
};

std::vector<CarriedThing> SortedThings(UpdateBagWorld& World) {
    std::vector<CarriedThing> Things;
    World.Each<BagItemComponent, world::TransformComponent>(
        [&](world::EntityId /*Entity*/, const BagItemComponent& Item, const world::TransformComponent& Place) {
            Things.push_back(CarriedThing{.Item = Item, .Position = Place.Position});
        }
    );
    std::ranges::sort(Things, {}, [](const CarriedThing& Thing) {
        return Thing.Item.Order;
    });
    return Things;
}

void DescribeSelected(BagResource& Bag, const CarriedThing& Thing) {
    const std::string_view Kind = Thing.Item.Kind.GetText();
    Bag.NameKey = std::format("item.{}", Kind);
    Bag.NoteKey = std::format("item.{}.note", Kind);
    Bag.SortKey = std::format("sort.{}", Thing.Item.Sort.GetText());
    Bag.ItemWeight = std::format("{:.1f}", Thing.Item.WeightKg);
    Bag.Picture = std::format("game://ui/ui_showcase/items/{}.png", Kind);
    Bag.Photo = std::format("game://ui/ui_showcase/paper/photo_{}.png", Kind);
    Bag.Position = Thing.Position;
}

void UpdateBag(UpdateBagWorld& World) {
    BagResource& Bag = World.GetResource<BagResource>();
    const std::vector<CarriedThing> Things = SortedThings(World);
    if (Things.empty()) {
        return;
    }
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == SelectAction && Message.Item && *Message.Item != Bag.Selected) {
            Bag.Selected = *Message.Item;
            ++Bag.Selections;
        }
    }
    Bag.Selected = std::min(Bag.Selected, static_cast<u32>(Things.size() - 1));
    Bag.Items.clear();
    f32 WeightKg = 0.0f;
    for (const CarriedThing& Thing : Things) {
        const auto Index = static_cast<u32>(Bag.Items.size());
        const f32 ThingKg = Thing.Item.WeightKg * static_cast<f32>(Thing.Item.Count);
        WeightKg += ThingKg;
        Bag.Items.push_back(
            BagItem{
                .Number = std::format("{}", Index + 1),
                .NameKey = std::format("item.{}", Thing.Item.Kind.GetText()),
                .SortKey = std::format("sort.{}", Thing.Item.Sort.GetText()),
                .Count = Thing.Item.Count,
                .Weight = std::format("{:.1f}", ThingKg),
                .Selected = Index == Bag.Selected,
                .Resting = Index != Bag.Selected,
                .LabelPosition = Thing.Position.Translated(Thing.Item.LabelOffsetM),
            }
        );
    }
    DescribeSelected(Bag, Things[Bag.Selected]);
    Bag.Weight = std::format("{:.1f}", WeightKg);
    if (const world::EntityId Entity = World.Find<BagComponent>(); Entity.IsValid()) {
        const f32 LimitKg = World.Get<BagComponent>(Entity).LimitKg;
        Bag.Limit = std::format("{:.1f}", LimitKg);
        Bag.Fill = LimitKg > 0.0f ? std::format("{:.1f}%", 100.0f * std::min(WeightKg / LimitKg, 1.0f)) : "0%";
    }
}

}  // namespace

const core::TypeDescriptor& BagItemComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BagItemComponent>("UI showcase: a thing the player carries")
            .Requires<world::TransformComponent>()
            .Field("Order", &BagItemComponent::Order)
            .Describe("Place in the list, from 0")
            .Field("Kind", &BagItemComponent::Kind)
            .Describe("Its texts are the keys item.<Kind> and item.<Kind>.note")
            .Field("Sort", &BagItemComponent::Sort)
            .Describe("Its text is the key sort.<Sort>")
            .Field("Count", &BagItemComponent::Count)
            .Field("WeightKg", &BagItemComponent::WeightKg)
            .Describe("Of one")
            .Field("LabelOffsetM", &BagItemComponent::LabelOffsetM)
            .Describe("Where its name is shown, from the thing itself")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BagComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BagComponent>("UI showcase: the bag").Field("LimitKg", &BagComponent::LimitKg).Build();
    return Descriptor;
}

const core::TypeDescriptor& BagItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BagItem>("UI showcase: a thing in the bag, as a screen shows it")
            .Field("Number", &BagItem::Number)
            .Field("NameKey", &BagItem::NameKey)
            .Field("SortKey", &BagItem::SortKey)
            .Field("Count", &BagItem::Count)
            .Field("Weight", &BagItem::Weight)
            .Field("Selected", &BagItem::Selected)
            .Field("Resting", &BagItem::Resting)
            .Describe("Not selected")
            .Field("LabelPosition", &BagItem::LabelPosition)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BagResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BagResource>("UI showcase: the bag as its screens show it")
            .Field("Selected", &BagResource::Selected)
            .ReadOnlyNotSaved()
            .Field("Selections", &BagResource::Selections)
            .Describe("Goes up with every selection, to play a clip again")
            .ReadOnlyNotSaved()
            .Field("Items", &BagResource::Items)
            .ReadOnlyNotSaved()
            .Field("NameKey", &BagResource::NameKey)
            .ReadOnlyNotSaved()
            .Field("NoteKey", &BagResource::NoteKey)
            .ReadOnlyNotSaved()
            .Field("SortKey", &BagResource::SortKey)
            .ReadOnlyNotSaved()
            .Field("ItemWeight", &BagResource::ItemWeight)
            .ReadOnlyNotSaved()
            .Field("Picture", &BagResource::Picture)
            .ReadOnlyNotSaved()
            .Field("Photo", &BagResource::Photo)
            .ReadOnlyNotSaved()
            .Field("Position", &BagResource::Position)
            .ReadOnlyNotSaved()
            .Field("Weight", &BagResource::Weight)
            .ReadOnlyNotSaved()
            .Field("Limit", &BagResource::Limit)
            .ReadOnlyNotSaved()
            .Field("Fill", &BagResource::Fill)
            .Describe("Of the weight bar, a Node length")
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterBagComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<BagItemComponent>();
    Components.RegisterComponent<BagComponent>();
    Components.RegisterGameResource<BagResource>();
    Components.RegisterUiAction(SelectAction.GetText());
}

void RegisterBagSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.update_bag", .Stage = world::SystemStage::Gameplay}, UpdateBag);
}

}  // namespace plana::games::showcase
