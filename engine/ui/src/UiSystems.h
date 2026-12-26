#pragma once

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiStyle.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/GameResource.h"
#include "plana/world/World.h"

using YGNodeRef = struct YGNode*;
using YGConfigRef = struct YGConfig*;

namespace plana::ui {

struct UiListRow {
    core::StringId List;
    u32 Item = 0;
};

template <typename WorldType>
[[nodiscard]] world::EntityId ParentOf(WorldType& World, world::EntityId Entity) {
    const auto* Parent = World.template TryGet<world::ChildOfComponent>(Entity);
    return Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
}

// The entity itself or its nearest ancestor that matches.
template <typename WorldType, typename MatchesFunction>
[[nodiscard]] world::EntityId FindSelfOrAncestor(
    WorldType& World,
    world::EntityId Entity,
    const MatchesFunction& Matches
) {
    while (Entity.IsValid() && !Matches(Entity)) {
        Entity = ParentOf(World, Entity);
    }
    return Entity;
}

template <typename WorldType>
[[nodiscard]] std::optional<UiListRow> FindListRow(WorldType& World, world::EntityId Entity) {
    const world::EntityId Child = FindSelfOrAncestor(World, Entity, [&World](world::EntityId At) {
        const world::EntityId Parent = ParentOf(World, At);
        return Parent.IsValid() && World.template Has<UiListRuntimeComponent>(Parent);
    });
    if (!Child.IsValid()) {
        return std::nullopt;
    }
    const world::EntityId List = ParentOf(World, Child);
    const auto& Rows = World.template Get<UiListRuntimeComponent>(List);
    const auto Row = std::ranges::find(Rows.RowEntities, Child, [&World](const world::EntityRef& Item) {
        return World.Resolve(Item);
    });
    if (Row == Rows.RowEntities.end()) {
        return std::nullopt;
    }
    const auto* Name = World.template TryGet<world::NameComponent>(List);
    return UiListRow{
        .List = Name != nullptr ? core::StringId::FromText(Name->Name) : core::StringId{},
        .Item = Rows.RowItemIndexes[static_cast<usize>(Row - Rows.RowEntities.begin())],
    };
}

template <typename WorldType>
[[nodiscard]] UiRequestedAction MakeAction(
    WorldType& World,
    world::EntityId Control,
    core::StringId Action,
    f32 Input,
    std::string Text
) {
    UiRequestedAction Asked{.Action = Action, .Input = Input, .Text = std::move(Text)};
    if (const std::optional<UiListRow> Row = FindListRow(World, Control); Row.has_value()) {
        Asked.Item = Row->Item;
        Asked.List = Row->List;
    }
    return Asked;
}

template <typename WorldType>
[[nodiscard]] f32 PixelsPerReferencePixel(const WorldType& World) {
    return std::max(World.template GetResource<UiScale>().Factor, 0.001f);
}

[[nodiscard]] inline bool Scrolls(const NodeComponent& Style) {
    return Style.OverflowY == UiOverflow::Scroll;
}

template <typename WorldType>
void ScrollBy(WorldType& World, world::EntityId Entity, f32 Pixels) {
    auto* Scroll = World.template TryGet<ScrollPositionComponent>(Entity);
    const auto* Placed = World.template TryGet<NodeRuntimeComponent>(Entity);
    if (Scroll == nullptr || Placed == nullptr) {
        return;
    }
    const f32 Reach = Placed->ScrollReachPixels().y / PixelsPerReferencePixel(World);
    Scroll->OffsetPixels.y = std::clamp(Scroll->OffsetPixels.y + Pixels, 0.0f, Reach);
}

[[nodiscard]] inline f32 PixelsToShow(const NodeRuntimeComponent& Item, const NodeRuntimeComponent& View) {
    const NodeArea Shown = View.InsideBorder();
    const f32 ViewTop = Shown.MinPixels.y;
    const f32 ViewBottom = Shown.MaxPixels().y;
    const f32 ItemTop = Item.PositionPixels.y;
    const f32 ItemBottom = ItemTop + Item.SizePixels.y;
    if (ItemTop < ViewTop || Item.SizePixels.y > Shown.SizePixels.y) {
        return ItemTop - ViewTop;
    }
    return std::max(ItemBottom - ViewBottom, 0.0f);
}

// Scrolls the nearest scrolling node above Entity until Entity shows.
template <typename WorldType>
void ScrollIntoView(WorldType& World, world::EntityId Entity) {
    const auto* Item = World.template TryGet<NodeRuntimeComponent>(Entity);
    if (Item == nullptr) {
        return;
    }
    for (world::EntityId At = ParentOf(World, Entity); At.IsValid(); At = ParentOf(World, At)) {
        const auto* Style = World.template TryGet<NodeComponent>(At);
        const auto* View = World.template TryGet<NodeRuntimeComponent>(At);
        if (Style != nullptr && View != nullptr && Scrolls(*Style) && World.template Has<ScrollPositionComponent>(At)) {
            ScrollBy(World, At, PixelsToShow(*Item, *View) / PixelsPerReferencePixel(World));
            return;
        }
    }
}

class UiLayoutService {
public:
    static constexpr std::string_view ServiceName = "UiLayout";
    static constexpr bool OutsideSimulation = true;

    UiLayoutService();
    ~UiLayoutService();

    UiLayoutService(const UiLayoutService&) = delete;
    UiLayoutService& operator=(const UiLayoutService&) = delete;

    struct Entry {
        world::EntityId Entity{};
        YGNodeRef Node = nullptr;
        std::vector<Entry*> Children;
        NodeComponent Style{};
        f32 StyleFactor = 0.0f;
        f32 ScrollBarPixels = 0.0f;
        u64 SeenFrame = 0;
    };

    std::vector<Entry*> Nodes;
    std::vector<Entry*> Roots;

    [[nodiscard]] Entry& Acquire(world::EntityId Entity);
    void Prune(u64 SeenFrame);
    [[nodiscard]] usize GetNodeCount() const noexcept {
        return Entries.size();
    }

private:
    YGConfigRef Config = nullptr;
    std::unordered_map<u64, Entry> Entries;
};

class UiImageService {
public:
    static constexpr std::string_view ServiceName = "UiImages";
    static constexpr bool OutsideSimulation = true;

    explicit UiImageService(UiImageResolver InResolve)
        : Resolve(std::move(InResolve)) {}

    [[nodiscard]] const UiImageInfo* Find(const std::string& Path);
    [[nodiscard]] usize GetImageCount() const noexcept {
        return Images.size();
    }

    void ClearIfRevisionChanged(u64 InImageRevision) {
        if (ImageRevision != InImageRevision) {
            ImageRevision = InImageRevision;
            Images.clear();
        }
    }

private:
    UiImageResolver Resolve;
    u64 ImageRevision = 0;
    std::unordered_map<std::string, UiImageInfo> Images;
};

class UiVideoService {
public:
    static constexpr std::string_view ServiceName = "UiVideos";
    static constexpr bool OutsideSimulation = true;

    explicit UiVideoService(UiVideoPlayer InPlay)
        : Play(std::move(InPlay)) {}

    [[nodiscard]] std::optional<UiVideoFrame> Show(const UiVideoPlayOptions& Shown) {
        return Play ? Play(Shown) : std::nullopt;
    }

private:
    UiVideoPlayer Play;
};

struct UiGameField {
    const world::GameResourceSlot* Slot = nullptr;
    const core::FieldDescriptor* Field = nullptr;
};

[[nodiscard]] std::optional<UiGameField> FindGameField(const world::World& Game, const UiBindSource& Source);
[[nodiscard]] std::string SourceText(const UiBindSource& Source);

// What the bindings and lists of one frame read from the game world, each field once.
struct UiBindingFrame {
    static constexpr std::string_view ServiceName = "UiBindingFrame";
    static constexpr bool OutsideSimulation = true;

    UiBindingFrame() = default;
    ~UiBindingFrame() = default;
    UiBindingFrame(const UiBindingFrame&) = delete;
    UiBindingFrame& operator=(const UiBindingFrame&) = delete;

    void Begin(const world::World* InGame, const std::optional<core::Json>& InPreviewItem) {
        Rows.clear();
        Fields.clear();
        ArrayElements.clear();
        Game = InGame;
        PreviewItem = InPreviewItem.has_value() ? &*InPreviewItem : nullptr;
    }

    // Null when the game has no such field, or no value of its resource.
    [[nodiscard]] const core::Json* ReadGameValue(const UiBindSource& Source);

    const world::World* Game = nullptr;
    const core::Json* PreviewItem = nullptr;
    std::unordered_map<const core::FieldDescriptor*, core::Json> Fields;
    std::unordered_map<const core::FieldDescriptor*, std::unordered_map<usize, core::Json>> ArrayElements;
    std::unordered_map<u64, const core::Json*> Rows;
};

// The list item the entity shows: its row's, or the preview item of a template opened alone.
template <typename WorldType>
[[nodiscard]] const core::Json* FindItem(WorldType& World, const UiBindingFrame& Frame, world::EntityId Entity) {
    const world::EntityId Row = FindSelfOrAncestor(World, Entity, [&Frame](world::EntityId At) {
        return Frame.Rows.contains(At.Pack64());
    });
    return Row.IsValid() ? Frame.Rows.at(Row.Pack64()) : Frame.PreviewItem;
}

struct UiTextures {
    static constexpr std::string_view ResourceName = "UiTextures";

    std::unordered_map<core::StringId, UiImageInfo, core::StringIdHasher> Textures;
};

struct UiDrawings {
    static constexpr std::string_view ResourceName = "UiDrawings";

    std::unordered_map<core::StringId, UiDrawing, core::StringIdHasher> Drawings;
};

struct UiScrollBarDrag {
    static constexpr std::string_view ResourceName = "UiScrollBarDrag";

    world::EntityRef Node{};
    f32 GrabPixels = 0.0f;
};

struct UiDrag {
    static constexpr std::string_view ResourceName = "UiDrag";

    world::EntityRef Source{};
    core::Vec2 StartPixels{0.0f, 0.0f};
    bool Dragging = false;
};

struct UiPointer {
    static constexpr std::string_view ResourceName = "UiPointer";

    std::optional<core::Vec2> LastPixels;
    bool Moved = false;
    core::Vec2 MovedPixels{0.0f, 0.0f};
    // Where the held slider's thumb was taken, from its middle; for an endless slider, where it was pressed.
    f32 ThumbOffsetPixels = 0.0f;
};

// Where each entity of the open screens stands in its screen file.
struct UiFileOrder {
    static constexpr std::string_view ResourceName = "UiFileOrder";

    std::unordered_map<u64, usize> PlaceOf;
};

struct UiListItemKind {
    core::FieldKind ElementKind = core::FieldKind::Object;
    // Null when the items' fields are known only once they are read: preview items and items that hold any JSON.
    const core::TypeDescriptor* Type = nullptr;

    [[nodiscard]] static UiListItemKind OfList(const core::FieldDescriptor& List);
};

using UiListTemplates = std::unordered_map<std::string, core::Json>;

[[nodiscard]] core::Result<UiListItemKind> FindListItemKind(const world::World* Game, const UiBindSource& Source);
[[nodiscard]] core::Result<void> CheckEntityBindings(
    const core::Json& Components,
    const world::World* Game,
    const UiListItemKind* Item
);
[[nodiscard]] std::optional<f32> FindTemplateRowHeight(const core::Json& Template);
void SyncListItems(world::World& Ui, const UiListTemplates& Templates, UiBindingFrame& Frame);
[[nodiscard]] world::EntityId SpawnTemplate(world::World& Ui, const core::Json& Template, world::EntityId Parent);

struct SliderTrack {
    core::Vec2 Min{0.0f, 0.0f};
    core::Vec2 Size{0.0f, 0.0f};
    core::Vec2 TravelStart{0.0f, 0.0f};
    f32 TravelPixels = 0.0f;
    core::Vec2 ThumbSize{0.0f, 0.0f};
};

[[nodiscard]] SliderTrack PlaceSliderTrack(const NodeRuntimeComponent& Placed, const UiSliderStyle& Style, f32 Scale);

struct ScrollBarPlace {
    core::Vec2 TrackMin{0.0f, 0.0f};
    core::Vec2 TrackSize{0.0f, 0.0f};
    core::Vec2 ThumbMin{0.0f, 0.0f};
    core::Vec2 ThumbSize{0.0f, 0.0f};
    f32 TravelPixels = 0.0f;
    f32 ReachPixels = 0.0f;
};

[[nodiscard]] std::optional<ScrollBarPlace> PlaceScrollBar(
    const NodeRuntimeComponent& Placed,
    const UiScrollBarStyle& Style,
    f32 Scale
);

// The last stop at or before Byte.
[[nodiscard]] UiCaretStop FindCaretStop(std::span<const UiCaretStop> Stops, u32 Byte);
[[nodiscard]] u32 NearestCaretByte(std::span<const UiCaretStop> Stops, f32 XPixels, u32 Line);

[[nodiscard]] core::Result<void> AddFocusSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddTextInputSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddBindSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddLayoutSystems(UiScheduler& Systems);
[[nodiscard]] f32 Ease(UiEasing Easing, f32 T);

[[nodiscard]] core::Result<void> AddStackSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddTransitionSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddClipSystems(UiScheduler& Systems);

}  // namespace plana::ui
