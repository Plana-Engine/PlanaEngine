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
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/GameResource.h"
#include "plana/world/World.h"

namespace plana::ui {

UiListItemKind UiListItemKind::OfList(const core::FieldDescriptor& List) {
    return {
        .ElementKind = List.ElementKind,
        .Type = List.DescribeElementType != nullptr ? &List.DescribeElementType() : nullptr,
    };
}

core::Result<UiListItemKind> FindListItemKind(const world::World* Game, const UiBindSource& Source) {
    if (Game == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "lists need the game world (UiWorld::SetGameWorld)");
    }
    const std::optional<UiGameField> Found =
        Source.Resource == UiListItemSource ? std::nullopt : FindGameField(*Game, Source);
    if (!Found || Found->Field->Kind != core::FieldKind::Array) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("list source '{}' is not an array field of a game resource", SourceText(Source))
        );
    }
    return UiListItemKind::OfList(*Found->Field);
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
        ViewPixels = Placed->InsidePadding().SizePixels.y;
    }
    const f32 View = ViewPixels / Factor;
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

// The game array a list shows: a whole JSON array, or a field whose elements are read one at a time.
struct ListArray {
    const core::Json* Whole = nullptr;
    std::unordered_map<usize, core::Json>* Elements = nullptr;
    const core::FieldDescriptor* Field = nullptr;
    const void* Instance = nullptr;
    u32 Count = 0;

    [[nodiscard]] const core::Json& At(u32 Index) const {
        if (Whole != nullptr) {
            return (*Whole)[Index];
        }
        const auto [Found, IsNew] = Elements->try_emplace(Index);
        if (IsNew) {
            Found->second = Field->ReadArrayElementJson(Instance, Index, core::FieldFilter::All);
        }
        return Found->second;
    }
};

std::optional<ListArray> WholeArray(const core::Json* Array) {
    if (Array == nullptr || !Array->IsArray()) {
        return std::nullopt;
    }
    return ListArray{.Whole = Array, .Count = static_cast<u32>(Array->Size())};
}

std::optional<ListArray> ReadListArray(
    const world::World& Ui,
    UiBindingFrame& Frame,
    world::EntityId List,
    const UiBindSource& From
) {
    if (From.Resource == UiListItemSource) {
        const core::Json* Item = FindItem(Ui, Frame, List);
        return Item != nullptr ? WholeArray(Item->Find(From.Field)) : std::nullopt;
    }
    const std::optional<UiGameField> Found = FindGameField(*Frame.Game, From);
    if (!Found || Found->Field->Kind != core::FieldKind::Array) {
        return std::nullopt;
    }
    const core::FieldDescriptor& Field = *Found->Field;
    const void* Instance = Found->Slot->Find(*Frame.Game);
    if (Instance == nullptr || Frame.Fields.contains(&Field) || !Field.GetArraySize || !Field.ReadArrayElementJson) {
        return WholeArray(Frame.ReadGameValue(From));
    }
    return ListArray{
        .Elements = &Frame.ArrayElements[&Field],
        .Field = &Field,
        .Instance = Instance,
        .Count = static_cast<u32>(Field.GetArraySize(Instance)),
    };
}

struct ListTree {
    f32 IndentPixels = 0.0f;
    std::vector<u32> Expanded;
    std::vector<u32> Depths;
    std::vector<u32> ShownItems;

    [[nodiscard]] bool HasChildren(u32 Item) const {
        return Item + 1 < Depths.size() && Depths[Item + 1] > Depths[Item];
    }
};

struct TreeToggle {
    world::EntityId Entity{};
    u32 Item = 0;
};

std::vector<TreeToggle> FindToggles(world::World& Ui, const UiListRuntimeComponent& Rows) {
    std::unordered_map<u64, u32> ItemOfRow;
    for (const auto& [Row, Item] : std::views::zip(Rows.RowEntities, Rows.RowItemIndexes)) {
        if (const world::EntityId Entity = Ui.Resolve(Row); Entity.IsValid()) {
            ItemOfRow.emplace(Entity.Pack64(), Item);
        }
    }
    std::vector<TreeToggle> Toggles;
    if (ItemOfRow.empty()) {
        return Toggles;
    }
    Ui.Each<TreeToggleComponent>([&](world::EntityId Toggle, const TreeToggleComponent&) {
        const world::EntityId Row = FindSelfOrAncestor(Ui, Toggle, [&ItemOfRow](world::EntityId At) {
            return ItemOfRow.contains(At.Pack64());
        });
        if (Row.IsValid()) {
            Toggles.push_back(TreeToggle{.Entity = Toggle, .Item = ItemOfRow.at(Row.Pack64())});
        }
    });
    return Toggles;
}

std::vector<u32> ReadExpanded(world::World& Ui, world::EntityId List, const UiListRuntimeComponent& Rows, u32 Count) {
    const auto* State = Ui.TryGet<UiTreeRuntimeComponent>(List);
    std::vector<u32> Expanded = State != nullptr ? State->Expanded : std::vector<u32>{};
    for (const TreeToggle& Toggle : FindToggles(Ui, Rows)) {
        const bool Checked = Ui.Get<CheckboxComponent>(Toggle.Entity).Checked;
        const auto At = std::ranges::lower_bound(Expanded, Toggle.Item);
        const bool WasExpanded = At != Expanded.end() && *At == Toggle.Item;
        if (Checked && !WasExpanded) {
            Expanded.insert(At, Toggle.Item);
        } else if (!Checked && WasExpanded) {
            Expanded.erase(At);
        }
    }
    std::erase_if(Expanded, [Count](u32 Item) {
        return Item >= Count;
    });
    return Expanded;
}

std::vector<u32> ReadDepths(const ListArray& Array) {
    std::vector<u32> Depths;
    Depths.reserve(Array.Count);
    for (u32 Index = 0; Index < Array.Count; ++Index) {
        const core::Json* Depth = Array.At(Index).Find("Depth");
        const f64 Value = Depth != nullptr ? Depth->AsF64().value_or(0.0) : 0.0;
        Depths.push_back(static_cast<u32>(std::max(Value, 0.0)));
    }
    return Depths;
}

std::vector<u32> FindShownItems(const std::vector<u32>& Depths, const std::vector<u32>& Expanded) {
    constexpr u32 NothingHidden = std::numeric_limits<u32>::max();
    std::vector<u32> Shown;
    u32 HiddenBelow = NothingHidden;
    for (u32 Item = 0; Item < Depths.size(); ++Item) {
        if (Depths[Item] <= HiddenBelow) {
            HiddenBelow = std::ranges::binary_search(Expanded, Item) ? NothingHidden : Depths[Item];
            Shown.push_back(Item);
        }
    }
    return Shown;
}

std::optional<ListTree> ReadTree(
    world::World& Ui,
    world::EntityId List,
    const UiListRuntimeComponent& Rows,
    const ListArray& Array
) {
    const auto* Settings = Ui.TryGet<UiTreeComponent>(List);
    if (Settings == nullptr) {
        return std::nullopt;
    }
    ListTree Tree{
        .IndentPixels = Settings->IndentPixels,
        .Expanded = ReadExpanded(Ui, List, Rows, Array.Count),
        .Depths = ReadDepths(Array),
        .ShownItems = {},
    };
    Tree.ShownItems = FindShownItems(Tree.Depths, Tree.Expanded);
    return Tree;
}

void WriteTree(world::World& Ui, world::EntityId List, const UiListRuntimeComponent& Rows, ListTree Tree) {
    for (const TreeToggle& Toggle : FindToggles(Ui, Rows)) {
        Ui.Get<CheckboxComponent>(Toggle.Entity).Checked = std::ranges::binary_search(Tree.Expanded, Toggle.Item);
        const world::Visibility Wanted =
            Tree.HasChildren(Toggle.Item) ? world::Visibility::Inherited : world::Visibility::Hidden;
        Ui.Set(Toggle.Entity, world::VisibilityComponent{.Value = Wanted});
    }
    Ui.AddOrReplace<UiTreeRuntimeComponent>(
        UiWrite,
        List,
        UiTreeRuntimeComponent{.Expanded = std::move(Tree.Expanded)}
    );
}

u32 PickTemplate(const UiListComponent& List, const core::Json& Item) {
    const std::string* Named = Item.IsObject() ? Item["Template"].AsString() : nullptr;
    if (Named == nullptr) {
        return 0u;
    }
    const auto Found = std::ranges::find(List.ItemTemplates, *Named);
    return Found != List.ItemTemplates.end() ? static_cast<u32>(Found - List.ItemTemplates.begin()) + 1u : 0u;
}

}  // namespace

std::optional<f32> FindTemplateRowHeight(const core::Json& Template) {
    for (const core::Json& Entity : Template["Entities"].Elements()) {
        const core::Json& Components = Entity["Components"];
        if (Components.Contains(world::ChildOfComponent::DescribeType().Name)) {
            continue;
        }
        const core::Result<UiLength> Height =
            core::FieldCodec<UiLength>::FromJson(Components[NodeComponent::DescribeType().Name]["Height"]);
        if (Height && Height->Kind == UiLength::Unit::Px && Height->Value > 0.0f) {
            return Height->Value;
        }
        return std::nullopt;
    }
    return std::nullopt;
}

namespace {

bool HidesItsSubtree(const world::World& Ui, world::EntityId Entity) {
    if (const auto* Node = Ui.TryGet<NodeComponent>(Entity); Node != nullptr && Node->Display == UiDisplay::None) {
        return true;
    }
    const world::EntityId Parent = world::ParentOf(Ui, Entity);
    const auto* Page = Ui.TryGet<TabPageComponent>(Entity);
    const auto* Tabs = Ui.TryGet<TabsComponent>(Parent);
    if (Page != nullptr && Tabs != nullptr && Tabs->Selected != Page->Name) {
        return true;
    }
    const auto* Menu = Ui.TryGet<MenuRuntimeComponent>(Parent);
    return Ui.Has<PopupComponent>(Entity) && Menu != nullptr && !Menu->Open;
}

bool IsInHiddenSubtree(const world::World& Ui, world::EntityId List) {
    return FindSelfOrAncestor(
               Ui,
               List,
               [&Ui](world::EntityId At) {
                   return HidesItsSubtree(Ui, At);
               }
    ).IsValid();
}

void DespawnRows(world::World& Ui, world::EntityId List) {
    const auto* Rows = Ui.TryGet<UiListRuntimeComponent>(List);
    if (Rows == nullptr || Rows->RowEntities.empty()) {
        return;
    }
    const std::vector<world::EntityRef> Items = Rows->RowEntities;
    for (const world::EntityRef& Item : Items) {
        if (const world::EntityId Entity = Ui.Resolve(Item); Entity.IsValid()) {
            Ui.Despawn(Entity);
        }
    }
    Ui.AddOrReplace<UiListRuntimeComponent>(UiWrite, List, UiListRuntimeComponent{});
}

// UiListComponent::Template, then its ItemTemplates; empty when one did not load.
std::vector<const core::Json*> FindListTemplates(const UiListTemplates& Templates, const UiListComponent& Source) {
    std::vector<const core::Json*> Found;
    const auto Add = [&](const std::string& Path) {
        const auto Template = Templates.find(Path);
        Found.push_back(Template != Templates.end() ? &Template->second : nullptr);
    };
    Add(Source.Template);
    std::ranges::for_each(Source.ItemTemplates, Add);
    return std::ranges::contains(Found, nullptr) ? std::vector<const core::Json*>{} : Found;
}

struct WantedRow {
    std::string Key;
    u32 Item = 0;
    u32 TemplateIndex = 0;
    usize Position = 0;
};

std::string ReadRowKey(const core::Json& Item, u32 Index) {
    const core::Json* const Key = Item.IsObject() ? Item.Find("Key") : nullptr;
    const std::string* const Text = Key != nullptr ? Key->AsString() : nullptr;
    return Text != nullptr && !Text->empty() ? *Text : std::to_string(Index);
}

// The key of the row whose text is being typed; empty when there is none.
std::string FindTypedRow(const world::World& Ui, const UiListRuntimeComponent& Rows) {
    const auto* const Focus = Ui.TryGetResource<InputFocus>();
    const world::EntityId Focused = Focus != nullptr ? Ui.Resolve(Focus->Focused) : world::EntityId{};
    const auto* const Typing = Ui.TryGet<TextInputRuntimeComponent>(Focused);
    if (Typing == nullptr || !Typing->Editing) {
        return {};
    }
    for (const auto& [Row, Key] : std::views::zip(Rows.RowEntities, Rows.Keys)) {
        const world::EntityId Entity = Ui.Resolve(Row);
        if (Entity.IsValid() && FindSelfOrAncestor(Ui, Focused, [Entity](world::EntityId At) {
                                    return At == Entity;
                                }).IsValid()) {
            return Key;
        }
    }
    return {};
}

// The rows that still show the same item with the same template, by item.
std::unordered_map<u32, world::EntityId> KeepWantedRows(
    world::World& Ui,
    const UiListRuntimeComponent& Old,
    const std::vector<WantedRow>& Wanted
) {
    std::unordered_map<u32, world::EntityId> Kept;
    std::unordered_map<std::string_view, const WantedRow*> WantedByKey;
    for (const WantedRow& Row : Wanted) {
        WantedByKey.emplace(Row.Key, &Row);
    }
    for (const auto& [Row, Key, TemplateIndex] : std::views::zip(Old.RowEntities, Old.Keys, Old.TemplateIndexes)) {
        const world::EntityId Entity = Ui.Resolve(Row);
        if (!Entity.IsValid()) {
            continue;
        }
        const auto Same = WantedByKey.find(Key);
        const bool Keeps = Same != WantedByKey.end() && Same->second->TemplateIndex == TemplateIndex &&
            Kept.emplace(Same->second->Item, Entity).second;
        if (!Keeps) {
            Ui.Despawn(Entity);
        }
    }
    return Kept;
}

void SyncList(world::World& Ui, const UiListTemplates& Templates, UiBindingFrame& Frame, world::EntityId List) {
    if (IsInHiddenSubtree(Ui, List)) {
        DespawnRows(Ui, List);
        return;
    }
    const UiListComponent Source = Ui.Get<UiListComponent>(List);
    const std::vector<const core::Json*> ListTemplates = FindListTemplates(Templates, Source);
    const std::optional<ListArray> Array = ReadListArray(Ui, Frame, List, Source.From);
    if (ListTemplates.empty() || !Array.has_value()) {
        return;
    }
    const auto* OldRows = Ui.TryGet<UiListRuntimeComponent>(List);
    const UiListRuntimeComponent Old = OldRows != nullptr ? *OldRows : UiListRuntimeComponent{};
    std::optional<ListTree> Tree = ReadTree(Ui, List, Old, *Array);
    const u32 Shown = Tree.has_value() ? static_cast<u32>(Tree->ShownItems.size()) : Array->Count;
    const std::optional<f32> RowHeight = Source.Virtual ? FindTemplateRowHeight(*ListTemplates.front()) : std::nullopt;
    const RowRange View =
        RowHeight.has_value() ? FindRowsInView(Ui, List, *RowHeight, Shown) : RowRange{.First = 0, .End = Shown};

    std::vector<WantedRow> Wanted;
    const auto Want = [&](usize Position) {
        const u32 Item = Tree.has_value() ? Tree->ShownItems[Position] : static_cast<u32>(Position);
        Wanted.push_back(
            WantedRow{
                .Key = RowHeight.has_value() ? ReadRowKey(Array->At(Item), Item) : std::to_string(Item),
                .Item = Item,
                .TemplateIndex = PickTemplate(Source, Array->At(Item)),
                .Position = Position,
            }
        );
    };
    for (usize Position = View.First; Position < View.End; ++Position) {
        Want(Position);
    }
    // The row being typed in stays when it is scrolled out of view.
    if (const std::string Typed = FindTypedRow(Ui, Old);
        !Typed.empty() && !std::ranges::contains(Wanted, Typed, &WantedRow::Key)) {
        for (usize Position = 0; Position < Shown; ++Position) {
            Want(Position);
            if (Wanted.back().Key == Typed) {
                break;
            }
            Wanted.pop_back();
        }
    }
    const std::unordered_map<u32, world::EntityId> Kept = KeepWantedRows(Ui, Old, Wanted);

    UiListRuntimeComponent Rows{
        .RowEntities = {},
        .RowItemIndexes = {},
        .TemplateIndexes = {},
        .Keys = {},
        .ShownItemCount = Shown,
        .RowHeightReferencePixels = RowHeight.value_or(0.0f),
    };
    for (const WantedRow& Row : Wanted) {
        const auto Found = Kept.find(Row.Item);
        const world::EntityId Entity =
            Found != Kept.end() ? Found->second : SpawnTemplate(Ui, *ListTemplates[Row.TemplateIndex], List);
        if (RowHeight.has_value()) {
            const f32 Indent = Tree.has_value() ? static_cast<f32>(Tree->Depths[Row.Item]) * Tree->IndentPixels : 0.0f;
            PlaceVirtualRow(Ui, Entity, Row.Position, *RowHeight, Indent);
        }
        Frame.Rows.emplace(Entity.Pack64(), &Array->At(Row.Item));
        Rows.RowEntities.push_back(Ui.MakeRef(Entity));
        Rows.RowItemIndexes.push_back(Row.Item);
        Rows.TemplateIndexes.push_back(Row.TemplateIndex);
        Rows.Keys.push_back(Row.Key);
    }
    if (Tree.has_value()) {
        WriteTree(Ui, List, Rows, *std::move(Tree));
    }
    Ui.AddOrReplace<UiListRuntimeComponent>(UiWrite, List, std::move(Rows));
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
    for (const core::Json& Entry : Template["Entities"].Elements()) {
        const std::string* Name = Entry["Name"].AsString();
        const world::EntityId Entity = Ui.Spawn(Name != nullptr ? *Name : "");
        if (const std::string* Uuid = Entry["Uuid"].AsString(); Uuid != nullptr) {
            Spawned.emplace(*Uuid, Entity);
        }
        Pending.emplace_back(Entity, &Entry);
    }
    world::EntityId Root{};
    const std::string_view ChildOfName = world::ChildOfComponent::DescribeType().Name;
    for (const auto& [Entity, Entry] : Pending) {
        core::Json Components = (*Entry)["Components"];
        world::EntityId ParentEntity = Parent;
        if (Components.Contains(ChildOfName)) {
            if (const std::string* ParentUuid = Components[ChildOfName]["Parent"].AsString(); ParentUuid != nullptr) {
                const auto Found = Spawned.find(*ParentUuid);
                ParentEntity = Found != Spawned.end() ? Found->second : Parent;
            }
            Components.Erase(ChildOfName);
        } else {
            Root = Entity;
        }
        ApplyTemplateComponents(Ui, Entity, Components);
        Ui.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = Ui.MakeRef(ParentEntity)});
        if (auto* Splitter = Ui.TryGet<SplitterComponent>(Entity); Splitter != nullptr) {
            if (const auto Found = Spawned.find(Splitter->Target.Id.ToString()); Found != Spawned.end()) {
                Splitter->Target = Ui.MakeRef(Found->second);
            }
        }
    }
    return Root;
}

}  // namespace plana::ui
