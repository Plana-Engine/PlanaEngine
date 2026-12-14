// ui.bind and the list step: game resource fields copied into UI fields (UiBind) and lists of template copies, one
// per item of a game array (UiList); and the checks a screen file's bindings pass when it loads.

#include <algorithm>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/GameResource.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::ui {

namespace {

std::string SourceText(const UiBindSource& Source) {
    const core::Json Written = core::FieldCodec<UiBindSource>::ToJson(Source);
    return Written.AsString() != nullptr ? *Written.AsString() : std::string();
}

struct GameField {
    const world::GameResourceSlot* Slot = nullptr;
    const core::FieldDescriptor* Field = nullptr;
};

std::optional<GameField> FindGameField(const world::World& Game, const UiBindSource& Source) {
    for (const world::GameResourceSlot& Slot : Game.GetGameResources()) {
        if (Slot.Descriptor->Name != Source.Resource.GetText()) {
            continue;
        }
        for (const core::FieldDescriptor& Field : Slot.Descriptor->Fields) {
            if (Field.JsonKey == Source.Field) {
                return GameField{.Slot = &Slot, .Field = &Field};
            }
        }
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<core::Json> ReadGameValue(const world::World& Game, const UiBindSource& Source) {
    const std::optional<GameField> Found = FindGameField(Game, Source);
    if (!Found) {
        return std::nullopt;
    }
    const void* Instance = Found->Slot->Find(Game);
    if (Instance == nullptr) {
        return std::nullopt;
    }
    return Found->Field->ReadJson(Instance);
}

bool IsScalarKind(core::FieldKind Kind) {
    switch (Kind) {
        case core::FieldKind::Bool:
        case core::FieldKind::Int32:
        case core::FieldKind::UInt32:
        case core::FieldKind::Int64:
        case core::FieldKind::UInt64:
        case core::FieldKind::Float32:
        case core::FieldKind::Float64:
        case core::FieldKind::String:
        case core::FieldKind::StringId:
        case core::FieldKind::Enum:
            return true;
        case core::FieldKind::Vector2:
        case core::FieldKind::Vector3:
        case core::FieldKind::Vector4:
        case core::FieldKind::Quaternion:
        case core::FieldKind::WorldPosition64:
        case core::FieldKind::Uuid:
        case core::FieldKind::Array:
        case core::FieldKind::Object:
            return false;
    }
    return false;
}

// Whether a field of Kind fits Target; an Object value (a list item's member) is checked when it is read.
bool FitsTarget(UiBindTarget Target, core::FieldKind Kind) {
    if (Kind == core::FieldKind::Object) {
        return true;
    }
    switch (Target) {
        case UiBindTarget::TextArg:
            return IsScalarKind(Kind);
        case UiBindTarget::TextKey:
        case UiBindTarget::TextStyle:
        case UiBindTarget::PanelStyle:
        case UiBindTarget::Image:
            return Kind == core::FieldKind::String || Kind == core::FieldKind::StringId;
        case UiBindTarget::Visibility:
        case UiBindTarget::CheckboxChecked:
            return Kind == core::FieldKind::Bool;
        case UiBindTarget::DropdownSelected:
            return Kind == core::FieldKind::Int32 || Kind == core::FieldKind::UInt32 ||
                Kind == core::FieldKind::Int64 || Kind == core::FieldKind::UInt64;
        case UiBindTarget::SliderValue:
            return Kind == core::FieldKind::Int32 || Kind == core::FieldKind::UInt32 ||
                Kind == core::FieldKind::Int64 || Kind == core::FieldKind::UInt64 || Kind == core::FieldKind::Float32 ||
                Kind == core::FieldKind::Float64;
        case UiBindTarget::WorldAnchor:
            return Kind == core::FieldKind::WorldPosition64 || Kind == core::FieldKind::Vector3;
    }
    return false;
}

std::string_view TargetComponent(UiBindTarget Target) {
    switch (Target) {
        case UiBindTarget::TextArg:
        case UiBindTarget::TextKey:
        case UiBindTarget::TextStyle:
            return TextComponent::DescribeType().Name;
        case UiBindTarget::PanelStyle:
            return PanelComponent::DescribeType().Name;
        case UiBindTarget::Image:
            return ImageNodeComponent::DescribeType().Name;
        case UiBindTarget::Visibility:
            return world::VisibilityComponent::DescribeType().Name;
        case UiBindTarget::WorldAnchor:
            return UiWorldAnchorComponent::DescribeType().Name;
        case UiBindTarget::CheckboxChecked:
            return CheckboxComponent::DescribeType().Name;
        case UiBindTarget::SliderValue:
            return SliderComponent::DescribeType().Name;
        case UiBindTarget::DropdownSelected:
            return DropdownComponent::DescribeType().Name;
    }
    return {};
}

// --- ui.bind ---

using BindWorld = world::SystemWorld<
    world::Reads<
        UiBindComponent,
        world::ChildOfComponent,
        UiListComponent,
        UiListRuntimeComponent,
        UiGameWorld,
        UiPreviewItem>,
    world::Writes<
        TextComponent,
        PanelComponent,
        ImageNodeComponent,
        world::VisibilityComponent,
        UiWorldAnchorComponent,
        CheckboxComponent,
        SliderComponent,
        DropdownComponent>>;

// The list item Entity was made for (itself or an ancestor is an item of a UiList); outside every list, the preview
// item of a template shown alone, else nullopt.
std::optional<core::Json> ReadItemValue(BindWorld& World, const world::World& Game, world::EntityId Entity) {
    world::EntityId Current = Entity;
    for (u32 Depth = 0; Depth < world::World::MaxTransformParentDepth && Current.IsValid(); ++Depth) {
        const auto* Parent = World.TryGet<world::ChildOfComponent>(Current);
        const world::EntityId ParentEntity = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
        if (!ParentEntity.IsValid()) {
            return World.GetResource<UiPreviewItem>().Value;
        }
        const auto* Items = World.TryGet<UiListRuntimeComponent>(ParentEntity);
        const auto* List = World.TryGet<UiListComponent>(ParentEntity);
        if (Items != nullptr && List != nullptr) {
            const auto Found = std::ranges::find_if(Items->Items, [&](const world::EntityRef& Item) {
                return World.Resolve(Item) == Current;
            });
            if (Found != Items->Items.end()) {
                const std::optional<core::Json> Array = ReadGameValue(Game, List->From);
                const auto Index = static_cast<usize>(Found - Items->Items.begin());
                if (!Array || !Array->IsArray() || Index >= Array->Size()) {
                    return std::nullopt;
                }
                return (*Array)[Index];
            }
        }
        Current = ParentEntity;
    }
    return std::nullopt;
}

std::optional<core::Json> ReadSource(
    BindWorld& World,
    const world::World& Game,
    world::EntityId Entity,
    const UiBindSource& Source
) {
    if (Source.Resource != UiListItemSource) {
        return ReadGameValue(Game, Source);
    }
    std::optional<core::Json> Item = ReadItemValue(World, Game, Entity);
    if (!Item || Source.Field.empty()) {
        return Item;
    }
    if (!Item->IsObject() || !Item->Contains(Source.Field)) {
        return std::nullopt;
    }
    return (*Item)[Source.Field];
}

void ApplyBinding(BindWorld& World, world::EntityId Entity, const UiBinding& Binding, const core::Json& Value) {
    switch (Binding.To) {
        case UiBindTarget::TextArg:
            if (auto* Text = World.TryGet<TextComponent>(Entity);
                Text != nullptr && (Value.IsString() || Value.IsNumber() || Value.IsBool())) {
                if (const core::Json* Current = Text->Args.Find(Binding.ArgName);
                    Current == nullptr || !(*Current == Value)) {
                    Text->Args.Set(Binding.ArgName, Value);
                }
            }
            return;
        case UiBindTarget::TextKey:
        case UiBindTarget::TextStyle:
            if (auto* Text = World.TryGet<TextComponent>(Entity); Text != nullptr && Value.IsString()) {
                core::StringId& Field = Binding.To == UiBindTarget::TextKey ? Text->Key : Text->Style;
                Field = core::StringId::FromText(*Value.AsString());
            }
            return;
        case UiBindTarget::PanelStyle:
            if (auto* Panel = World.TryGet<PanelComponent>(Entity); Panel != nullptr && Value.IsString()) {
                Panel->Style = core::StringId::FromText(*Value.AsString());
            }
            return;
        case UiBindTarget::Image:
            if (auto* Image = World.TryGet<ImageNodeComponent>(Entity); Image != nullptr && Value.IsString()) {
                if (Image->Image != *Value.AsString()) {
                    Image->Image = *Value.AsString();
                }
            }
            return;
        case UiBindTarget::Visibility:
            if (auto* Visibility = World.TryGet<world::VisibilityComponent>(Entity);
                Visibility != nullptr && Value.IsBool()) {
                Visibility->Value =
                    Value.AsBool().value_or(true) ? world::Visibility::Inherited : world::Visibility::Hidden;
            }
            return;
        case UiBindTarget::WorldAnchor:
            if (auto* Anchor = World.TryGet<UiWorldAnchorComponent>(Entity); Anchor != nullptr) {
                if (core::Result<core::WorldPosition64> Position =
                        core::FieldCodec<core::WorldPosition64>::FromJson(Value);
                    Position) {
                    Anchor->Position = *Position;
                }
            }
            return;
        case UiBindTarget::CheckboxChecked:
            if (auto* Checkbox = World.TryGet<CheckboxComponent>(Entity); Checkbox != nullptr && Value.IsBool()) {
                Checkbox->Checked = Value.AsBool().value_or(false);
            }
            return;
        case UiBindTarget::SliderValue:
            if (auto* Slider = World.TryGet<SliderComponent>(Entity); Slider != nullptr && Value.IsNumber()) {
                Slider->Value = Slider->Clamp(static_cast<f32>(Value.AsF64().value_or(0.0)));
            }
            return;
        case UiBindTarget::DropdownSelected:
            if (auto* Dropdown = World.TryGet<DropdownComponent>(Entity); Dropdown != nullptr && Value.IsNumber()) {
                Dropdown->Selected = static_cast<u32>(std::max(Value.AsF64().value_or(0.0), 0.0));
            }
            return;
    }
}

void BindSystem(BindWorld& World) {
    PLANA_PROFILE_SCOPE("ui.bind");
    const world::World* Game = World.GetResource<UiGameWorld>().Game;
    if (Game == nullptr) {
        return;
    }
    World.Each<UiBindComponent>([&](world::EntityId Entity, const UiBindComponent& Bind) {
        for (const UiBinding& Binding : Bind.Bindings) {
            // A source gone since the screen loaded (a game reloaded without it) leaves the field as it was.
            if (const std::optional<core::Json> Value = ReadSource(World, *Game, Entity, Binding.From)) {
                ApplyBinding(World, Entity, Binding, *Value);
            }
        }
    });
}

// --- Screen checks ---

core::Result<void> CheckBindingSource(
    const UiBindSource& Source,
    UiBindTarget Target,
    const world::World* Game,
    const UiListItemKind* Item
) {
    const std::string Written = SourceText(Source);
    if (Source.Resource == UiListItemSource) {
        if (Item == nullptr) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("source '{}' names a list item outside a UiList template", Written)
            );
        }
        const core::FieldKind Kind = Source.Field.empty() ? Item->ElementKind : core::FieldKind::Object;
        if (!Source.Field.empty() && Item->ElementKind != core::FieldKind::Object) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("source '{}': the list's items are not objects", Written)
            );
        }
        if (!FitsTarget(Target, Kind)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("source '{}' is a {} item, which its target cannot take", Written, core::EnumName(Kind))
            );
        }
        return {};
    }
    if (Game == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "bindings need the game world (UiWorld::SetGameWorld)");
    }
    const std::optional<GameField> Found = FindGameField(*Game, Source);
    if (!Found) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("source '{}': the game has no such resource field", Written)
        );
    }
    if (!FitsTarget(Target, Found->Field->Kind)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "source '{}' is a {} field, which its target cannot take",
                Written,
                core::EnumName(Found->Field->Kind)
            )
        );
    }
    return {};
}

}  // namespace

core::Result<void> AddBindSystems(UiScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem<UiStage>(
            {.Name = "ui.bind", .Stage = UiStage::Prepare, .Before = {"ui.text_resolve"}},
            &BindSystem
        )
    );
}

core::Result<core::FieldKind> FindListElementKind(const world::World* Game, const UiBindSource& Source) {
    if (Game == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "lists need the game world (UiWorld::SetGameWorld)");
    }
    const std::optional<GameField> Found =
        Source.Resource == UiListItemSource ? std::nullopt : FindGameField(*Game, Source);
    if (!Found || Found->Field->Kind != core::FieldKind::Array) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("list source '{}' is not an array field of a game resource", SourceText(Source))
        );
    }
    return Found->Field->ElementKind;
}

core::Result<void> CheckEntityBindings(
    const core::Json& Components,
    const world::World* Game,
    const UiListItemKind* Item
) {
    if (!Components.Contains(UiBindComponent::DescribeType().Name)) {
        return {};
    }
    const core::Json& Bind = Components[UiBindComponent::DescribeType().Name];
    core::Result<std::vector<UiBinding>> Bindings =
        core::FieldCodec<std::vector<UiBinding>>::FromJson(Bind["bindings"]);
    if (!Bindings) {
        return core::Fail(Bindings.error().Code, std::format("UiBind: {}", Bindings.error().Message));
    }
    for (const UiBinding& Binding : *Bindings) {
        const std::string_view Target = TargetComponent(Binding.To);
        if (!Components.Contains(Target)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("UiBind writes {}, which this entity does not have", Target)
            );
        }
        if (core::Result<void> Checked = CheckBindingSource(Binding.From, Binding.To, Game, Item); !Checked) {
            return core::Fail(Checked.error().Code, std::format("UiBind: {}", Checked.error().Message));
        }
    }
    return {};
}

void SyncListItems(world::World& Ui, const UiListTemplates& Templates, const world::World* Game) {
    PLANA_PROFILE_SCOPE("ui.list");
    if (Game == nullptr) {
        return;
    }
    std::vector<world::EntityId> Lists;
    Ui.Each<UiListComponent>([&](world::EntityId Entity, const UiListComponent&) {
        Lists.push_back(Entity);
    });
    for (const world::EntityId List : Lists) {
        const UiListComponent Source = *Ui.TryGet<UiListComponent>(List);
        const auto Template = Templates.find(Source.Template);
        const std::optional<core::Json> Array = ReadGameValue(*Game, Source.From);
        if (Template == Templates.end() || !Array || !Array->IsArray()) {
            continue;
        }
        UiListRuntimeComponent Items = Ui.TryGet<UiListRuntimeComponent>(List) != nullptr
            ? *Ui.TryGet<UiListRuntimeComponent>(List)
            : UiListRuntimeComponent{};
        std::erase_if(Items.Items, [&](const world::EntityRef& Item) {
            return !Ui.Resolve(Item).IsValid();
        });
        while (Items.Items.size() > Array->Size()) {
            (void)Ui.Despawn(Ui.Resolve(Items.Items.back()));
            Items.Items.pop_back();
        }
        while (Items.Items.size() < Array->Size()) {
            const world::EntityId Root = SpawnTemplate(Ui, Template->second, List);
            if (!Root.IsValid()) {
                break;
            }
            Items.Items.push_back(Ui.MakeRef(Root));
        }
        Items.ItemCount = static_cast<u32>(Items.Items.size());
        Ui.AddOrReplace<UiListRuntimeComponent>(UiWrite, List, std::move(Items));
    }
}

world::EntityId SpawnTemplate(world::World& Ui, const core::Json& Template, world::EntityId Parent) {
    // Template uuids name entities inside the file only; each copy gets new entities, linked to the copy's own.
    std::unordered_map<std::string, world::EntityId> Spawned;
    std::vector<std::pair<world::EntityId, const core::Json*>> Pending;
    for (const core::Json& Entry : Template["entities"].Elements()) {
        const world::EntityId Entity = Ui.Spawn(Entry["name"].AsString() != nullptr ? *Entry["name"].AsString() : "");
        if (const std::string* Uuid = Entry["uuid"].AsString(); Uuid != nullptr) {
            Spawned.emplace(*Uuid, Entity);
        }
        Pending.emplace_back(Entity, &Entry);
    }
    world::EntityId Root{};
    const std::string_view ChildOfName = world::ChildOfComponent::DescribeType().Name;
    for (const auto& [Entity, Entry] : Pending) {
        core::Json Components = (*Entry)["components"];
        world::EntityId ParentEntity = Parent;
        if (Components.Contains(ChildOfName)) {
            const std::string* ParentUuid = Components[ChildOfName]["parent"].AsString();
            const auto Found = ParentUuid != nullptr ? Spawned.find(*ParentUuid) : Spawned.end();
            ParentEntity = Found != Spawned.end() ? Found->second : Parent;
            (void)Components.Erase(ChildOfName);
        } else {
            Root = Entity;
        }
        // The template was checked when its screen loaded, so its components apply.
        (void)Ui.ApplyEntityComponentsJson(Entity, Components);
        Ui.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = Ui.MakeRef(ParentEntity)});
    }
    return Root;
}

}  // namespace plana::ui
