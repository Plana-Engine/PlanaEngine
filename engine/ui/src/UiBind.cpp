#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiWriteKey.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/GameResource.h"
#include "plana/world/InputPrompts.h"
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

const core::Json* ReadGameValue(UiBindingFrame& Frame, const UiBindSource& Source) {
    const std::optional<GameField> Found = FindGameField(*Frame.Game, Source);
    if (!Found) {
        return nullptr;
    }
    if (const auto Cached = Frame.Fields.find(Found->Field); Cached != Frame.Fields.end()) {
        return &Cached->second;
    }
    const void* Instance = Found->Slot->Find(*Frame.Game);
    if (Instance == nullptr) {
        return nullptr;
    }
    return &Frame.Fields.emplace(Found->Field, Found->Field->ReadJson(Instance, core::FieldFilter::All)).first->second;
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
        case UiBindTarget::TextInputText:
        case UiBindTarget::NodeLeft:
        case UiBindTarget::NodeTop:
        case UiBindTarget::NodeWidth:
        case UiBindTarget::NodeHeight:
        case UiBindTarget::DragPayload:
        case UiBindTarget::Texture:
        case UiBindTarget::Drawing:
            return Kind == core::FieldKind::String || Kind == core::FieldKind::StringId;
        case UiBindTarget::Visibility:
        case UiBindTarget::NodeDisplay:
        case UiBindTarget::CheckboxChecked:
        case UiBindTarget::ButtonDisabled:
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
        case UiBindTarget::TextInputText:
            return TextInputComponent::DescribeType().Name;
        case UiBindTarget::NodeLeft:
        case UiBindTarget::NodeTop:
        case UiBindTarget::NodeWidth:
        case UiBindTarget::NodeHeight:
        case UiBindTarget::NodeDisplay:
            return NodeComponent::DescribeType().Name;
        case UiBindTarget::ButtonDisabled:
            return ButtonComponent::DescribeType().Name;
        case UiBindTarget::DragPayload:
            return DragSourceComponent::DescribeType().Name;
        case UiBindTarget::Texture:
            return TextureNodeComponent::DescribeType().Name;
        case UiBindTarget::Drawing:
            return DrawingNodeComponent::DescribeType().Name;
    }
    return {};
}

using BindWorld = world::SystemWorld<
    world::Reads<UiBindComponent, world::ChildOfComponent, TextInputRuntimeComponent, UiPreviewItem>,
    world::Writes<
        UiBindingFrame,
        TextComponent,
        PanelComponent,
        ImageNodeComponent,
        world::VisibilityComponent,
        UiWorldAnchorComponent,
        CheckboxComponent,
        SliderComponent,
        DropdownComponent,
        TextInputComponent,
        NodeComponent,
        ButtonComponent,
        DragSourceComponent,
        TextureNodeComponent,
        DrawingNodeComponent>>;

const core::Json* FindItem(BindWorld& World, const UiBindingFrame& Frame, world::EntityId Entity) {
    for (u32 Depth = 0; Depth < world::World::MaxTransformParentDepth && Entity.IsValid(); ++Depth) {
        if (const auto Row = Frame.Rows.find(Entity.Pack64()); Row != Frame.Rows.end()) {
            return Row->second;
        }
        const auto* Parent = World.TryGet<world::ChildOfComponent>(Entity);
        Entity = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
        if (!Entity.IsValid()) {
            const auto& Preview = World.GetResource<UiPreviewItem>().Value;
            return Preview ? &*Preview : nullptr;
        }
    }
    return nullptr;
}

void SetNodeLength(BindWorld& World, world::EntityId Entity, UiLength NodeComponent::* Field, const core::Json& Value) {
    auto* const Node = World.TryGet<NodeComponent>(Entity);
    const core::Result<UiLength> Length = core::FieldCodec<UiLength>::FromJson(Value);
    if (Node != nullptr && Length && Node->*Field != *Length) {
        Node->*Field = *Length;
    }
}

void ApplyBinding(BindWorld& World, world::EntityId Entity, const UiBinding& Binding, const core::Json& Value) {
    switch (Binding.To) {
        case UiBindTarget::TextArg:
            if (auto* Text = World.TryGet<TextComponent>(Entity);
                Text != nullptr && (Value.IsString() || Value.IsNumber() || Value.IsBool())) {
                if (const core::Json* Current = Text->Args.Find(Binding.ArgName);
                    Current == nullptr || *Current != Value) {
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
            if (World.Has<world::VisibilityComponent>(Entity) && Value.IsBool()) {
                World.Set(
                    Entity,
                    world::VisibilityComponent{
                        .Value =
                            Value.AsBool().value_or(true) ? world::Visibility::Inherited : world::Visibility::Hidden
                    }
                );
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
        case UiBindTarget::TextInputText:
            if (auto* Input = World.TryGet<TextInputComponent>(Entity); Input != nullptr && Value.IsString()) {
                const auto* State = World.TryGet<TextInputRuntimeComponent>(Entity);
                if ((State == nullptr || !State->Editing) && Input->Text != *Value.AsString()) {
                    Input->Text = *Value.AsString();
                }
            }
            return;
        case UiBindTarget::NodeLeft:
            SetNodeLength(World, Entity, &NodeComponent::Left, Value);
            return;
        case UiBindTarget::NodeTop:
            SetNodeLength(World, Entity, &NodeComponent::Top, Value);
            return;
        case UiBindTarget::NodeWidth:
            SetNodeLength(World, Entity, &NodeComponent::Width, Value);
            return;
        case UiBindTarget::NodeHeight:
            SetNodeLength(World, Entity, &NodeComponent::Height, Value);
            return;
        case UiBindTarget::NodeDisplay:
            if (auto* Node = World.TryGet<NodeComponent>(Entity); Node != nullptr && Value.IsBool()) {
                const UiDisplay Display = Value.AsBool().value_or(true) ? UiDisplay::Flex : UiDisplay::None;
                if (Node->Display != Display) {
                    Node->Display = Display;
                }
            }
            return;
        case UiBindTarget::ButtonDisabled:
            if (auto* Button = World.TryGet<ButtonComponent>(Entity); Button != nullptr && Value.IsBool()) {
                Button->Disabled = Value.AsBool().value_or(false);
            }
            return;
        case UiBindTarget::DragPayload:
            if (auto* Source = World.TryGet<DragSourceComponent>(Entity);
                Source != nullptr && Value.IsString() && Source->Payload != *Value.AsString()) {
                Source->Payload = *Value.AsString();
            }
            return;
        case UiBindTarget::Texture:
            if (auto* Texture = World.TryGet<TextureNodeComponent>(Entity); Texture != nullptr && Value.IsString()) {
                Texture->Texture = core::StringId::FromText(*Value.AsString());
            }
            return;
        case UiBindTarget::Drawing:
            if (auto* Drawing = World.TryGet<DrawingNodeComponent>(Entity); Drawing != nullptr && Value.IsString()) {
                Drawing->Drawing = core::StringId::FromText(*Value.AsString());
            }
            return;
    }
}

void BindSystem(BindWorld& World) {
    PLANA_PROFILE_SCOPE("ui.bind");
    auto& Frame = World.GetResource<UiBindingFrame>();
    if (Frame.Game == nullptr) {
        return;
    }
    World.Each<UiBindComponent>([&](world::EntityId Entity, const UiBindComponent& Bind) {
        const core::Json* Item = nullptr;
        for (const UiBinding& Binding : Bind.Bindings) {
            const UiBindSource& Source = Binding.From;
            const core::Json* Value = nullptr;
            if (Source.Resource == UiListItemSource) {
                if (Item == nullptr) {
                    Item = FindItem(World, Frame, Entity);
                }
                Value = Item != nullptr && !Source.Field.empty() ? Item->Find(Source.Field) : Item;
            } else {
                Value = ReadGameValue(Frame, Source);
            }
            if (Value != nullptr) {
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

using InputPromptWorld =
    world::SystemWorld<world::Reads<UiBindingFrame, InputPromptComponent>, world::Writes<ImageNodeComponent>>;

void InputPromptSystem(InputPromptWorld& World) {
    PLANA_PROFILE_SCOPE("ui.input_prompt");
    const world::World* Game = World.GetResource<UiBindingFrame>().Game;
    const auto* Prompts = Game != nullptr ? Game->TryGetResource<world::InputPrompts>() : nullptr;
    World.Each<InputPromptComponent, ImageNodeComponent>(
        [&](world::EntityId, const InputPromptComponent& Prompt, ImageNodeComponent& Image) {
            const std::string* Found = Prompts != nullptr ? Prompts->FindActionImage(Prompt.Action) : nullptr;
            const std::string_view Wanted = Found != nullptr ? std::string_view(*Found) : std::string_view();
            if (Image.Image != Wanted) {
                Image.Image = std::string(Wanted);
            }
        }
    );
}

}  // namespace

core::Result<void> AddBindSystems(UiScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem<UiStage>(
                {.Name = "ui.bind", .Stage = UiStage::Prepare, .Before = {"ui.text_resolve"}},
                &BindSystem
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem<UiStage>(
            {.Name = "ui.input_prompt", .Stage = UiStage::Prepare, .After = {"ui.bind"}},
            &InputPromptSystem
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
    usize First = 0;
    usize End = 0;
};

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

void PlaceVirtualRow(world::World& Ui, world::EntityId Row, usize Position, f32 RowHeight, f32 IndentPixels) {
    auto* Node = Ui.TryGet<NodeComponent>(Row);
    if (Node == nullptr) {
        return;
    }
    NodeComponent Placed = *Node;
    Placed.PositionType = UiPositionType::Absolute;
    Placed.Top = UiLength::Px(static_cast<f32>(Position) * RowHeight);
    Placed.Left = UiLength::Px(IndentPixels);
    Placed.Right = UiLength::Px(0.0f);
    if (Placed != *Node) {
        *Node = Placed;
    }
}

struct TreeShape {
    std::vector<u32> Depths;
    std::vector<u32> ShownItems;
};

bool HasChildren(const TreeShape& Shape, u32 Item) {
    return Item + 1 < Shape.Depths.size() && Shape.Depths[Item + 1] > Shape.Depths[Item];
}

struct ListArrayView {
    UiBindingFrame* Frame = nullptr;
    const core::FieldDescriptor* Field = nullptr;
    const void* Instance = nullptr;
    const core::Json* InlineArray = nullptr;
    u32 Count = 0;

    [[nodiscard]] const core::Json& At(u32 Index) const {
        if (InlineArray != nullptr) {
            return (*InlineArray)[Index];
        }
        auto& Elements = Frame->ArrayElements[Field];
        if (const auto Cached = Elements.find(Index); Cached != Elements.end()) {
            return Cached->second;
        }
        return Elements.emplace(Index, Field->ReadArrayElementJson(Instance, Index, core::FieldFilter::All))
            .first->second;
    }
};

TreeShape ShapeTree(const ListArrayView& Array, const std::vector<u32>& Expanded) {
    TreeShape Shape;
    Shape.Depths.reserve(Array.Count);
    for (u32 Index = 0; Index < Array.Count; ++Index) {
        const core::Json& Item = Array.At(Index);
        const core::Json& Depth = Item.IsObject() ? Item["depth"] : core::Json();
        Shape.Depths.push_back(static_cast<u32>(std::max(Depth.AsF64().value_or(0.0), 0.0)));
    }
    u32 HiddenBelow = std::numeric_limits<u32>::max();
    for (u32 Item = 0; Item < Shape.Depths.size(); ++Item) {
        if (Shape.Depths[Item] > HiddenBelow) {
            continue;
        }
        HiddenBelow = std::ranges::binary_search(Expanded, Item) ? std::numeric_limits<u32>::max() : Shape.Depths[Item];
        Shape.ShownItems.push_back(Item);
    }
    return Shape;
}

std::vector<std::pair<world::EntityId, u32>> FindToggles(world::World& Ui, const std::unordered_map<u64, u32>& Rows) {
    std::vector<std::pair<world::EntityId, u32>> Toggles;
    if (Rows.empty()) {
        return Toggles;
    }
    Ui.Each<TreeToggleComponent>([&](world::EntityId Toggle, const TreeToggleComponent&) {
        world::EntityId Current = Toggle;
        for (u32 Depth = 0; Depth < world::World::MaxTransformParentDepth && Current.IsValid(); ++Depth) {
            if (const auto Found = Rows.find(Current.Pack64()); Found != Rows.end()) {
                Toggles.emplace_back(Toggle, Found->second);
                return;
            }
            const auto* Parent = Ui.TryGet<world::ChildOfComponent>(Current);
            Current = Parent != nullptr ? Ui.Resolve(Parent->Parent) : world::EntityId{};
        }
    });
    return Toggles;
}

std::unordered_map<u64, u32> RowItems(const world::World& Ui, const UiListRuntimeComponent& Rows) {
    std::unordered_map<u64, u32> Items;
    for (usize Row = 0; Row < Rows.Items.size() && Row < Rows.ItemIndexes.size(); ++Row) {
        if (const world::EntityId Entity = Ui.Resolve(Rows.Items[Row]); Entity.IsValid()) {
            Items.emplace(Entity.Pack64(), Rows.ItemIndexes[Row]);
        }
    }
    return Items;
}

void ReadToggles(world::World& Ui, const UiListRuntimeComponent& Rows, std::vector<u32>& Expanded) {
    for (const auto& [Toggle, Item] : FindToggles(Ui, RowItems(Ui, Rows))) {
        const bool Checked = Ui.Get<CheckboxComponent>(Toggle).Checked;
        const auto At = std::ranges::lower_bound(Expanded, Item);
        const bool Was = At != Expanded.end() && *At == Item;
        if (Checked && !Was) {
            Expanded.insert(At, Item);
        } else if (!Checked && Was) {
            Expanded.erase(At);
        }
    }
}

void WriteToggles(
    world::World& Ui,
    const UiListRuntimeComponent& Rows,
    const TreeShape& Shape,
    const std::vector<u32>& Expanded
) {
    for (const auto& [Toggle, Item] : FindToggles(Ui, RowItems(Ui, Rows))) {
        auto& Checkbox = Ui.Get<CheckboxComponent>(Toggle);
        Checkbox.Checked = std::ranges::binary_search(Expanded, Item);
        const world::Visibility Wanted =
            HasChildren(Shape, Item) ? world::Visibility::Inherited : world::Visibility::Hidden;
        Ui.Set(Toggle, world::VisibilityComponent{.Value = Wanted});
    }
}

u32 PickTemplate(const UiListComponent& List, const core::Json& Item) {
    const std::string* Named = Item.IsObject() ? Item["template"].AsString() : nullptr;
    if (Named == nullptr) {
        return 0u;
    }
    const auto Found = std::ranges::find(List.ItemTemplates, *Named);
    return Found != List.ItemTemplates.end() ? static_cast<u32>(Found - List.ItemTemplates.begin()) + 1u : 0u;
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

namespace {

bool IsListInHiddenSubtree(const world::World& Ui, world::EntityId List) {
    world::EntityId At = List;
    for (u32 Depth = 0; Depth < world::World::MaxTransformParentDepth && At.IsValid(); ++Depth) {
        if (const auto* Node = Ui.TryGet<NodeComponent>(At); Node != nullptr && Node->Display == UiDisplay::None) {
            return true;
        }
        const auto* Parent = Ui.TryGet<world::ChildOfComponent>(At);
        const world::EntityId ParentEntity = Parent != nullptr ? Ui.Resolve(Parent->Parent) : world::EntityId{};
        if (const auto* Page = Ui.TryGet<TabPageComponent>(At); Page != nullptr && ParentEntity.IsValid()) {
            if (const auto* Tabs = Ui.TryGet<TabsComponent>(ParentEntity);
                Tabs != nullptr && Tabs->Selected != Page->Name) {
                return true;
            }
        }
        if (Ui.Has<PopupComponent>(At) && ParentEntity.IsValid()) {
            if (const auto* Menu = Ui.TryGet<MenuRuntimeComponent>(ParentEntity); Menu != nullptr && !Menu->Open) {
                return true;
            }
        }
        At = ParentEntity;
    }
    return false;
}

std::optional<ListArrayView> ReadListArray(
    const world::World& Ui,
    UiBindingFrame& Frame,
    world::EntityId List,
    const UiBindSource& From
) {
    if (From.Resource != UiListItemSource) {
        const std::optional<GameField> Found = FindGameField(*Frame.Game, From);
        if (!Found || Found->Field->Kind != core::FieldKind::Array) {
            return std::nullopt;
        }
        if (const auto Cached = Frame.Fields.find(Found->Field); Cached != Frame.Fields.end()) {
            return Cached->second.IsArray()
                ? std::optional(
                      ListArrayView{.InlineArray = &Cached->second, .Count = static_cast<u32>(Cached->second.Size())}
                  )
                : std::nullopt;
        }
        const void* Instance = Found->Slot->Find(*Frame.Game);
        if (Instance == nullptr) {
            return std::nullopt;
        }
        if (Found->Field->GetArraySize && Found->Field->ReadArrayElementJson) {
            return ListArrayView{
                .Frame = &Frame,
                .Field = Found->Field,
                .Instance = Instance,
                .Count = static_cast<u32>(Found->Field->GetArraySize(Instance)),
            };
        }
        const core::Json* Array = ReadGameValue(Frame, From);
        return Array != nullptr && Array->IsArray()
            ? std::optional(ListArrayView{.InlineArray = Array, .Count = static_cast<u32>(Array->Size())})
            : std::nullopt;
    }
    world::EntityId Entity = List;
    for (u32 Depth = 0; Depth < world::World::MaxTransformParentDepth && Entity.IsValid(); ++Depth) {
        if (const auto Row = Frame.Rows.find(Entity.Pack64()); Row != Frame.Rows.end()) {
            const core::Json* Array = Row->second->Find(From.Field);
            return Array != nullptr && Array->IsArray()
                ? std::optional(ListArrayView{.InlineArray = Array, .Count = static_cast<u32>(Array->Size())})
                : std::nullopt;
        }
        const auto* Parent = Ui.TryGet<world::ChildOfComponent>(Entity);
        Entity = Parent != nullptr ? Ui.Resolve(Parent->Parent) : world::EntityId{};
    }
    return std::nullopt;
}

void SyncList(world::World& Ui, const UiListTemplates& Templates, UiBindingFrame& Frame, world::EntityId List) {
    if (IsListInHiddenSubtree(Ui, List)) {
        if (const auto* Old = Ui.TryGet<UiListRuntimeComponent>(List); Old != nullptr && !Old->Items.empty()) {
            for (const world::EntityRef& Item : Old->Items) {
                if (const world::EntityId Entity = Ui.Resolve(Item); Entity.IsValid()) {
                    Ui.Despawn(Entity);
                }
            }
            Ui.AddOrReplace<UiListRuntimeComponent>(UiWrite, List, UiListRuntimeComponent{});
        }
        return;
    }
    const auto Source = Ui.Get<UiListComponent>(List);
    std::vector<const core::Json*> ListTemplates;
    const auto AddTemplate = [&](const std::string& Path) {
        const auto Found = Templates.find(Path);
        ListTemplates.push_back(Found != Templates.end() ? &Found->second : nullptr);
    };
    AddTemplate(Source.Template);
    std::ranges::for_each(Source.ItemTemplates, AddTemplate);
    if (std::ranges::contains(ListTemplates, nullptr)) {
        return;
    }
    const std::optional<ListArrayView> Array = ReadListArray(Ui, Frame, List, Source.From);
    if (!Array.has_value()) {
        return;
    }
    const u32 Count = Array->Count;
    UiListRuntimeComponent Old = Ui.TryGet<UiListRuntimeComponent>(List) != nullptr
        ? *Ui.TryGet<UiListRuntimeComponent>(List)
        : UiListRuntimeComponent{};

    const auto* Tree = Ui.TryGet<UiTreeComponent>(List);
    const f32 Indent = Tree != nullptr ? Tree->IndentPixels : 0.0f;
    std::vector<u32> Expanded;
    TreeShape Shape;
    if (Tree != nullptr) {
        if (const auto* State = Ui.TryGet<UiTreeRuntimeComponent>(List); State != nullptr) {
            Expanded = State->Expanded;
        }
        ReadToggles(Ui, Old, Expanded);
        std::erase_if(Expanded, [&](u32 Item) {
            return Item >= Count;
        });
        Shape = ShapeTree(*Array, Expanded);
    }
    const u32 Shown = Tree != nullptr ? static_cast<u32>(Shape.ShownItems.size()) : Count;
    const std::optional<f32> RowHeight = Source.Virtual ? FindTemplateRowHeight(*ListTemplates.front()) : std::nullopt;
    const RowRange Wanted =
        RowHeight.has_value() ? FindRowsInView(Ui, List, *RowHeight, Shown) : RowRange{.First = 0, .End = Shown};
    const auto IsWantedItem = [&](u32 Item) {
        if (Tree != nullptr) {
            const auto WantedItems = std::span(Shape.ShownItems).subspan(Wanted.First, Wanted.End - Wanted.First);
            return std::ranges::binary_search(WantedItems, Item);
        }
        return Item >= Wanted.First && Item < Wanted.End;
    };

    std::unordered_map<u32, world::EntityId> Kept;
    for (usize Row = 0; Row < Old.Items.size(); ++Row) {
        const world::EntityId Entity = Ui.Resolve(Old.Items[Row]);
        if (!Entity.IsValid()) {
            continue;
        }
        const u32 Item = Row < Old.ItemIndexes.size() ? Old.ItemIndexes[Row] : static_cast<u32>(Row);
        const u32 OldTemplate = Row < Old.TemplateIndexes.size() ? Old.TemplateIndexes[Row] : 0u;
        if (Item < Count && IsWantedItem(Item) && !Kept.contains(Item) &&
            PickTemplate(Source, Array->At(Item)) == OldTemplate) {
            Kept.emplace(Item, Entity);
        } else {
            Ui.Despawn(Entity);
        }
    }
    UiListRuntimeComponent Items{
        .Items = {},
        .ItemIndexes = {},
        .TemplateIndexes = {},
        .ItemCount = Shown,
        .RowHeightPixels = RowHeight.value_or(0.0f),
    };
    for (usize Position = Wanted.First; Position < Wanted.End; ++Position) {
        const u32 Item = Tree != nullptr ? Shape.ShownItems[Position] : static_cast<u32>(Position);
        const core::Json& Element = Array->At(Item);
        const u32 TemplateIndex = PickTemplate(Source, Element);
        world::EntityId Row{};
        if (const auto Found = Kept.find(Item); Found != Kept.end()) {
            Row = Found->second;
        } else {
            Row = SpawnTemplate(Ui, *ListTemplates[TemplateIndex], List);
        }
        if (!Row.IsValid()) {
            break;
        }
        const f32 RowIndent = Tree != nullptr ? static_cast<f32>(Shape.Depths[Item]) * Indent : 0.0f;
        if (RowHeight.has_value()) {
            PlaceVirtualRow(Ui, Row, Position, *RowHeight, RowIndent);
        }
        Frame.Rows.emplace(Row.Pack64(), &Element);
        Items.Items.push_back(Ui.MakeRef(Row));
        Items.ItemIndexes.push_back(Item);
        Items.TemplateIndexes.push_back(TemplateIndex);
    }
    if (Tree != nullptr) {
        WriteToggles(Ui, Items, Shape, Expanded);
        Ui.AddOrReplace<UiTreeRuntimeComponent>(UiWrite, List, UiTreeRuntimeComponent{.Expanded = std::move(Expanded)});
    }
    Ui.AddOrReplace<UiListRuntimeComponent>(UiWrite, List, std::move(Items));
}

void ApplyTemplateComponents(world::World& Ui, world::EntityId Entity, const core::Json& Components) {
    if (core::Result<void> Applied = Ui.ApplyEntityComponentsJson(Entity, Components, core::FieldFilter::All);
        !Applied) {
        PLANA_LOG_ERROR("UI list row: {}", Applied.error().Message);
    }
}

}  // namespace

void SyncListItems(world::World& Ui, const UiListTemplates& Templates, UiBindingFrame& Frame) {
    PLANA_PROFILE_SCOPE("ui.list");
    for (const bool OfRowItem : {false, true}) {
        std::vector<world::EntityId> Lists;
        Ui.Each<UiListComponent>([&](world::EntityId Entity, const UiListComponent& List) {
            if ((List.From.Resource == UiListItemSource) == OfRowItem) {
                Lists.push_back(Entity);
            }
        });
        for (const world::EntityId List : Lists) {
            SyncList(Ui, Templates, Frame, List);
        }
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
        const core::Json& RawComponents = (*Entry)["components"];
        if (RawComponents.Contains(ChildOfName)) {
            core::Json Components = RawComponents;
            const std::string* ParentUuid = Components[ChildOfName]["parent"].AsString();
            const auto Found = ParentUuid != nullptr ? Spawned.find(*ParentUuid) : Spawned.end();
            const world::EntityId ParentEntity = Found != Spawned.end() ? Found->second : Parent;
            Components.Erase(ChildOfName);
            ApplyTemplateComponents(Ui, Entity, Components);
            Ui.AddOrReplace<world::ChildOfComponent>(
                Entity,
                world::ChildOfComponent{.Parent = Ui.MakeRef(ParentEntity)}
            );
        } else {
            Root = Entity;
            ApplyTemplateComponents(Ui, Entity, RawComponents);
            Ui.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = Ui.MakeRef(Parent)});
        }
        if (auto* Splitter = Ui.TryGet<SplitterComponent>(Entity); Splitter != nullptr) {
            if (const auto Found = Spawned.find(Splitter->Target.Id.ToString()); Found != Spawned.end()) {
                Splitter->Target = Ui.MakeRef(Found->second);
            }
        }
    }
    return Root;
}

}  // namespace plana::ui
