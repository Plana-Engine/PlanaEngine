#include "plana/games/showcase/ui_showcase/Storage.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId DropAction = "ui_showcase.drop_in_drawer"_id;
constexpr core::StringId PickAction = "ui_showcase.pick_drawer"_id;
constexpr core::StringId SortAction = "ui_showcase.sort_drawers"_id;

using UpdateStorageWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage>,
    world::Writes<StorageResource, StorageComponent, StoredItemComponent>>;

void SwapDrawers(UpdateStorageWorld& World, u32 From, u32 To) {
    World.Each<StoredItemComponent>([&](world::EntityId /*Entity*/, StoredItemComponent& Item) {
        if (Item.Drawer == From) {
            Item.Drawer = To;
        } else if (Item.Drawer == To) {
            Item.Drawer = From;
        }
    });
}

// Puts everything into the first drawers, by name.
void SortDrawers(UpdateStorageWorld& World) {
    std::vector<std::pair<std::string, u32>> Order;
    World.Each<StoredItemComponent>([&](world::EntityId /*Entity*/, const StoredItemComponent& Item) {
        Order.emplace_back(Item.Kind.GetText(), Item.Drawer);
    });
    std::ranges::sort(Order);
    World.Each<StoredItemComponent>([&](world::EntityId /*Entity*/, StoredItemComponent& Item) {
        const auto Found = std::ranges::find(Order, std::pair(Item.Kind.GetText(), Item.Drawer));
        Item.Drawer = static_cast<u32>(Found - Order.begin());
    });
}

[[nodiscard]] std::optional<u32> DrawerOf(const std::string& Payload, u32 Drawers) {
    u32 Drawer = 0;
    const auto [End, Error] = std::from_chars(Payload.data(), Payload.data() + Payload.size(), Drawer);
    return Error == std::errc{} && Drawer < Drawers ? std::optional(Drawer) : std::nullopt;
}

void ApplyActions(UpdateStorageWorld& World, StorageComponent& Chest, StorageResource& Shown) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == SortAction) {
            SortDrawers(World);
            ++Shown.Moves;
            continue;
        }
        if (!Message.Item.has_value() || *Message.Item >= Chest.Drawers) {
            continue;
        }
        if (Message.Action == PickAction) {
            Chest.Selected = *Message.Item;
        } else if (Message.Action == DropAction) {
            if (const std::optional<u32> From = DrawerOf(Message.Text, Chest.Drawers); From.has_value()) {
                SwapDrawers(World, *From, *Message.Item);
                Chest.Selected = *Message.Item;
                ++Shown.Moves;
            }
        }
    }
}

void UpdateStorage(UpdateStorageWorld& World) {
    StorageResource& Shown = World.GetResource<StorageResource>();
    const world::EntityId Entity = World.Find<StorageComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    StorageComponent& Chest = World.Get<StorageComponent>(Entity);
    ApplyActions(World, Chest, Shown);
    Shown.Drawers.assign(Chest.Drawers, DrawerItem{});
    for (u32 Drawer = 0; Drawer < Chest.Drawers; ++Drawer) {
        Shown.Drawers[Drawer].Payload = std::format("{}", Drawer);
        Shown.Drawers[Drawer].Selected = Drawer == Chest.Selected;
    }
    Shown.Used = 0;
    Shown.NameKey = "storage.empty";
    Shown.NoteKey = "storage.empty.note";
    Shown.Picture.clear();
    World.Each<StoredItemComponent>([&](world::EntityId /*Entity*/, const StoredItemComponent& Item) {
        if (Item.Drawer >= Chest.Drawers) {
            return;
        }
        DrawerItem& Drawer = Shown.Drawers[Item.Drawer];
        Drawer.Picture = std::format("game://ui/ui_showcase/items/{}.png", Item.Kind.GetText());
        Drawer.Count = Item.Count;
        Drawer.Filled = true;
        Drawer.Several = Item.Count > 1;
        ++Shown.Used;
        if (Drawer.Selected) {
            Shown.NameKey = std::format("item.{}", Item.Kind.GetText());
            Shown.NoteKey = std::format("item.{}.note", Item.Kind.GetText());
            Shown.Picture = Drawer.Picture;
        }
    });
}

}  // namespace

const core::TypeDescriptor& StoredItemComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<StoredItemComponent>("UI showcase: a thing in a drawer")
            .Field("Drawer", &StoredItemComponent::Drawer)
            .Describe("From 0, along the rows")
            .Field("Kind", &StoredItemComponent::Kind)
            .Describe("Its texts are the keys item.<Kind> and item.<Kind>.note")
            .Field("Count", &StoredItemComponent::Count)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& StorageComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<StorageComponent>("UI showcase: the chest")
                                                       .Field("Drawers", &StorageComponent::Drawers)
                                                       .Field("Selected", &StorageComponent::Selected)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DrawerItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DrawerItem>("UI showcase: a drawer, as the screen shows it")
            .Field("Payload", &DrawerItem::Payload)
            .Describe("What a drag from it carries: its index")
            .Field("Picture", &DrawerItem::Picture)
            .Field("Count", &DrawerItem::Count)
            .Field("Filled", &DrawerItem::Filled)
            .Field("Several", &DrawerItem::Several)
            .Field("Selected", &DrawerItem::Selected)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& StorageResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<StorageResource>("UI showcase: the chest as its screen shows it")
            .Field("Drawers", &StorageResource::Drawers)
            .ReadOnlyNotSaved()
            .Field("NameKey", &StorageResource::NameKey)
            .ReadOnlyNotSaved()
            .Field("NoteKey", &StorageResource::NoteKey)
            .ReadOnlyNotSaved()
            .Field("Picture", &StorageResource::Picture)
            .ReadOnlyNotSaved()
            .Field("Used", &StorageResource::Used)
            .ReadOnlyNotSaved()
            .Field("Moves", &StorageResource::Moves)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterStorageComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<StoredItemComponent>();
    Components.RegisterComponent<StorageComponent>();
    Components.RegisterGameResource<StorageResource>();
    Components.RegisterUiAction(DropAction.GetText());
    Components.RegisterUiAction(PickAction.GetText());
    Components.RegisterUiAction(SortAction.GetText());
}

void RegisterStorageSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.update_storage", .Stage = world::SystemStage::Gameplay}, UpdateStorage);
}

}  // namespace plana::games::showcase
