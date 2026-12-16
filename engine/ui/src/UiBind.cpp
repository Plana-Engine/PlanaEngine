// ui.bind and the list step: game resource fields copied into UI fields (UiBind) and lists of template copies, one
// per item of a game array (UiList); and the checks a screen file's bindings pass when it loads.

#include <algorithm>
#include <cmath>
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
            const auto Row = static_cast<usize>(Found - Items->Items.begin());
            if (Found != Items->Items.end() && Row < Items->ItemIndexes.size()) {
                const std::optional<core::Json> Array = ReadGameValue(Game, List->From);
                const usize Index = Items->ItemIndexes[Row];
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
            if (const std::optional<core::Json> Value = ReadSource(World, *Game, Entity, Binding.From)) {
                ApplyBinding(World, Entity, Binding, *Value);
            }
        }
    });
}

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

namespace {

struct RowRange {
    u32 First = 0;
    u32 End = 0;
};

// A virtual list's rows in view, one row more on each side so focus can move onto the next row; before the list's
// first layout its height counts as the whole display's.
RowRange FindRowsInView(const world::World& Ui, world::EntityId List, f32 RowHeight, u32 Count) {
    constexpr u32 ExtraRows = 1;
    const auto* Scale = Ui.TryGetResource<UiScale>();
    const auto* Display = Ui.TryGetResource<UiViewport>();
    const f32 Factor = Scale != nullptr && Scale->Factor > 0.0f ? Scale->Factor : 1.0f;
    const auto* Placed = Ui.TryGet<NodeRuntimeComponent>(List);
    f32 ViewPixels = Display != nullptr ? static_cast<f32>(Display->HeightPixels) : 0.0f;
    if (Placed != nullptr && Placed->SizePixels.y > 0.0f) {
        ViewPixels = Placed->SizePixels.y - Placed->BorderPixels.y - Placed->BorderPixels.w - Placed->PaddingPixels.y -
            Placed->PaddingPixels.w;
    }
    const f32 View = std::max(ViewPixels, 0.0f) / Factor;
    const f32 Reach = std::max((static_cast<f32>(Count) * RowHeight) - View, 0.0f);
    const auto* Scroll = Ui.TryGet<ScrollPositionComponent>(List);
    const f32 Top = Scroll != nullptr ? std::clamp(Scroll->OffsetPixels.y, 0.0f, Reach) : 0.0f;
    const f32 Bottom = Top + View;
    const auto FirstInView = static_cast<u32>(std::floor(Top / RowHeight));
    const auto EndInView = static_cast<u32>(std::ceil(Bottom / RowHeight));
    return RowRange{
        .First = std::min(FirstInView > ExtraRows ? FirstInView - ExtraRows : 0u, Count),
        .End = std::min(EndInView + ExtraRows, Count),
    };
}

void PlaceVirtualRow(world::World& Ui, world::EntityId Row, u32 Index, f32 RowHeight) {
    auto* Node = Ui.TryGet<NodeComponent>(Row);
    if (Node == nullptr) {
        return;
    }
    NodeComponent Placed = *Node;
    Placed.PositionType = UiPositionType::Absolute;
    Placed.Top = UiLength::Px(static_cast<f32>(Index) * RowHeight);
    Placed.Left = UiLength::Px(0.0f);
    Placed.Right = UiLength::Px(0.0f);
    if (!(Placed == *Node)) {
        *Node = Placed;
    }
}

}  // namespace

std::optional<f32> FindTemplateRowHeight(const core::Json& Template) {
    for (const core::Json& Entity : Template["entities"].Elements()) {
        const core::Json& Components = Entity["components"];
        if (Components.Contains(world::ChildOfComponent::DescribeType().Name)) {
            continue;
        }
        const core::Result<UiLength> Height =
            core::FieldCodec<UiLength>::FromJson(Components[NodeComponent::DescribeType().Name]["height"]);
        if (Height && Height->Kind == UiLength::Unit::Px && Height->Value > 0.0f) {
            return Height->Value;
        }
        return std::nullopt;
    }
    return std::nullopt;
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
        const auto Source = Ui.Get<UiListComponent>(List);
        const auto Template = Templates.find(Source.Template);
        const std::optional<core::Json> Array = ReadGameValue(*Game, Source.From);
        if (Template == Templates.end() || !Array || !Array->IsArray()) {
            continue;
        }
        const auto Count = static_cast<u32>(Array->Size());
        const std::optional<f32> RowHeight = Source.Virtual ? FindTemplateRowHeight(Template->second) : std::nullopt;
        const RowRange Wanted =
            RowHeight.has_value() ? FindRowsInView(Ui, List, *RowHeight, Count) : RowRange{.First = 0, .End = Count};

        UiListRuntimeComponent Old = Ui.TryGet<UiListRuntimeComponent>(List) != nullptr
            ? *Ui.TryGet<UiListRuntimeComponent>(List)
            : UiListRuntimeComponent{};
        std::unordered_map<u32, world::EntityId> Kept;
        for (usize Row = 0; Row < Old.Items.size(); ++Row) {
            const world::EntityId Entity = Ui.Resolve(Old.Items[Row]);
            if (!Entity.IsValid()) {
                continue;
            }
            const u32 Index = Row < Old.ItemIndexes.size() ? Old.ItemIndexes[Row] : static_cast<u32>(Row);
            if (Index >= Wanted.First && Index < Wanted.End && !Kept.contains(Index)) {
                Kept.emplace(Index, Entity);
            } else {
                (void)Ui.Despawn(Entity);
            }
        }
        UiListRuntimeComponent Items{
            .Items = {},
            .ItemIndexes = {},
            .ItemCount = Count,
            .RowHeightPixels = RowHeight.value_or(0.0f),
        };
        for (u32 Index = Wanted.First; Index < Wanted.End; ++Index) {
            world::EntityId Row{};
            if (const auto Found = Kept.find(Index); Found != Kept.end()) {
                Row = Found->second;
            } else {
                Row = SpawnTemplate(Ui, Template->second, List);
            }
            if (!Row.IsValid()) {
                break;
            }
            if (RowHeight.has_value()) {
                PlaceVirtualRow(Ui, Row, Index, *RowHeight);
            }
            Items.Items.push_back(Ui.MakeRef(Row));
            Items.ItemIndexes.push_back(Index);
        }
        Ui.AddOrReplace<UiListRuntimeComponent>(UiWrite, List, std::move(Items));
    }
}

world::EntityId SpawnTemplate(world::World& Ui, const core::Json& Template, world::EntityId Parent) {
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
        (void)Ui.ApplyEntityComponentsJson(Entity, Components);
        Ui.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = Ui.MakeRef(ParentEntity)});
    }
    return Root;
}

}  // namespace plana::ui
