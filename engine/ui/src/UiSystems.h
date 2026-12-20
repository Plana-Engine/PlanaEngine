#pragma once

#include <optional>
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
#include "plana/world/Entity.h"
#include "plana/world/World.h"

// Yoga keeps its nodes behind this opaque pointer; only UiLayout.cpp includes <yoga/Yoga.h>.
using YGNodeRef = struct YGNode*;
using YGConfigRef = struct YGConfig*;

namespace plana::ui {

// The UiList row that holds Entity (the nearest list): the list entity's name and the row's item index.
struct UiListRow {
    core::StringId List;
    u32 Item = 0;
};

template <typename WorldType>
[[nodiscard]] std::optional<UiListRow> FindListRow(WorldType& World, world::EntityId Entity) {
    world::EntityId Child = Entity;
    for (u32 Depth = 0; Depth < world::World::MaxTransformParentDepth && Child.IsValid(); ++Depth) {
        const auto* Parent = World.template TryGet<world::ChildOfComponent>(Child);
        const world::EntityId At = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
        if (const auto* List = At.IsValid() ? World.template TryGet<UiListRuntimeComponent>(At) : nullptr;
            List != nullptr) {
            for (usize Slot = 0; Slot < List->Items.size() && Slot < List->ItemIndexes.size(); ++Slot) {
                if (World.Resolve(List->Items[Slot]) == Child) {
                    const auto* Name = World.template TryGet<world::NameComponent>(At);
                    return UiListRow{
                        .List = Name != nullptr ? core::StringId::FromText(Name->Name) : core::StringId{},
                        .Item = List->ItemIndexes[Slot],
                    };
                }
            }
            return std::nullopt;
        }
        Child = At;
    }
    return std::nullopt;
}

// A control's action, with the list row it is in.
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

// The Yoga node of every UI Node entity, kept between frames so Yoga's layout cache skips unchanged subtrees. A cache
// only: losing it costs one full layout, never a different result (AGENTS.md rule `ecs-state-placement`). ui.layout
// prunes the entries of entities that no longer hold a Node every frame.
class UiLayoutService {
public:
    static constexpr std::string_view ServiceName = "UiLayout";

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
        u64 SeenFrame = 0;
    };

    // Rebuild links in ECS order each frame. ui.stack may reorder them only after Yoga has placed the nodes.
    // Entries live in an unordered_map, so inserts preserve pointers. Clear links before pruning stale entries.
    std::vector<Entry*> Nodes;
    std::vector<Entry*> Roots;

    [[nodiscard]] Entry& Acquire(world::EntityId Entity);
    // Frees the Yoga nodes of entries SeenFrame did not see.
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

    explicit UiImageService(UiImageResolver InResolve)
        : Resolve(std::move(InResolve)) {}

    [[nodiscard]] const UiImageInfo* Find(const std::string& Path);
    [[nodiscard]] usize GetImageCount() const noexcept {
        return Images.size();
    }

private:
    UiImageResolver Resolve;
    std::unordered_map<std::string, UiImageInfo> Images;
};

class UiVideoService {
public:
    static constexpr std::string_view ServiceName = "UiVideos";

    explicit UiVideoService(UiVideoPlayer InPlay)
        : Play(std::move(InPlay)) {}

    [[nodiscard]] std::optional<UiVideoFrame> Show(const UiVideoShow& Shown) const {
        return Play ? Play(Shown) : std::nullopt;
    }

private:
    UiVideoPlayer Play;
};

struct UiBindingFrame {
    static constexpr std::string_view ResourceName = "UiBindingFrame";

    UiBindingFrame() = default;
    ~UiBindingFrame() = default;
    UiBindingFrame(const UiBindingFrame&) = delete;
    UiBindingFrame& operator=(const UiBindingFrame&) = delete;
    UiBindingFrame(UiBindingFrame&&) = default;
    UiBindingFrame& operator=(UiBindingFrame&&) = default;

    void Begin(const world::World* InGame) {
        Rows.clear();
        Fields.clear();
        ArrayElements.clear();
        Game = InGame;
    }

    const world::World* Game = nullptr;
    // Read each source once. Rows point into immutable field values, stable across unordered_map rehashes.
    std::unordered_map<const core::FieldDescriptor*, core::Json> Fields;
    std::unordered_map<const core::FieldDescriptor*, std::unordered_map<usize, core::Json>> ArrayElements;
    std::unordered_map<u64, const core::Json*> Rows;
};

// The textures TextureNodes name, set by the UiWorld's owner (UiWorld::SetTexture).
struct UiTextures {
    static constexpr std::string_view ResourceName = "UiTextures";

    std::unordered_map<core::StringId, UiImageInfo, core::StringIdHasher> Textures;
};

// A press on a DragSource: it becomes a drag once the pointer moves a few pixels, and a drop on release.
// The scroll bar thumb the pointer holds: its Node, and where on the thumb (display pixels from its top) it was taken.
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

// Where the pointer stood on the last frame that had one, so only real pointer motion clears keyboard focus.
struct UiPointer {
    static constexpr std::string_view ResourceName = "UiPointer";

    std::optional<core::Vec2> LastPixels;
};

struct UiPreviewItem {
    static constexpr std::string_view ResourceName = "UiPreviewItem";

    std::optional<core::Json> Value;
};

inline constexpr std::string_view UiPreviewItemKey = "preview_item";
inline constexpr std::string_view UiInputModeKey = "input_mode";
inline constexpr std::string_view UiCancelActionKey = "cancel_action";

struct UiListItemKind {
    core::FieldKind ElementKind = core::FieldKind::Object;
};

using UiListTemplates = std::unordered_map<std::string, core::Json>;

[[nodiscard]] core::Result<core::FieldKind> FindListElementKind(const world::World* Game, const UiBindSource& Source);
[[nodiscard]] core::Result<void> CheckEntityBindings(
    const core::Json& Components,
    const world::World* Game,
    const UiListItemKind* Item
);
// A list template's row height: its root Node's height when that is a length in pixels.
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

// A scrolling Node's bar along its right edge (display pixels), or nothing while its content fits its box.
struct ScrollBarPlace {
    core::Vec2 TrackMin{0.0f, 0.0f};
    core::Vec2 TrackSize{0.0f, 0.0f};
    core::Vec2 ThumbMin{0.0f, 0.0f};
    core::Vec2 ThumbSize{0.0f, 0.0f};
    // How far the thumb can move, and how far the content can scroll, in display pixels.
    f32 TravelPixels = 0.0f;
    f32 ReachPixels = 0.0f;
};

[[nodiscard]] std::optional<ScrollBarPlace> PlaceScrollBar(
    const NodeRuntimeComponent& Placed,
    const UiScrollBarStyle& Style,
    f32 Scale
);

// The x of a caret before Byte (or after the last stop at or before it), from the text's left edge.
[[nodiscard]] f32 CaretX(const std::vector<UiCaretStop>& Stops, u32 Byte);
// The first line's caret stop nearest to XPixels.
[[nodiscard]] u32 NearestCaretByte(const std::vector<UiCaretStop>& Stops, f32 XPixels);

[[nodiscard]] core::Result<void> AddFocusSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddTextInputSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddBindSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddLayoutSystems(UiScheduler& Systems);
// Progress T (0..1) shaped by Easing, for UiTransition and UiClip.
[[nodiscard]] f32 Ease(UiEasing Easing, f32 T);

[[nodiscard]] core::Result<void> AddStackSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddTransitionSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddClipSystems(UiScheduler& Systems);

}  // namespace plana::ui
