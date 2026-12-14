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
        YGNodeRef Node = nullptr;
        // The style last given to Node, and the UiScale factor it was given at.
        NodeComponent Style{};
        f32 StyleFactor = 0.0f;
        // Set by the frame that last saw the entity.
        u64 SeenFrame = 0;
    };

    [[nodiscard]] Entry& Acquire(world::EntityId Entity);
    [[nodiscard]] Entry* Find(world::EntityId Entity) noexcept;
    // Frees the Yoga nodes of entries SeenFrame did not see.
    void Prune(u64 SeenFrame);
    [[nodiscard]] usize GetNodeCount() const noexcept {
        return Entries.size();
    }

private:
    YGConfigRef Config = nullptr;
    std::unordered_map<u64, Entry> Entries;
};

// The UI's images by cooked texture key, as the renderer answered (UiWorldConfig::ResolveImage). A cache only: what is
// not in it is asked for again.
class UiImageService {
public:
    static constexpr std::string_view ServiceName = "UiImages";

    explicit UiImageService(UiImageResolver InResolve)
        : Resolve(std::move(InResolve)) {}

    // The image at Path, or null while the renderer has none for it.
    [[nodiscard]] const UiImageInfo* Find(const std::string& Path);
    [[nodiscard]] usize GetImageCount() const noexcept {
        return Images.size();
    }

private:
    UiImageResolver Resolve;
    std::unordered_map<std::string, UiImageInfo> Images;
};

// The game World the UI reads (UiBind, UiList): set by UiWorld::SetGameWorld; null without one.
struct UiGameWorld {
    static constexpr std::string_view ResourceName = "UiGameWorld";

    const world::World* Game = nullptr;
};

// The item a list template's "item" sources read when the template is the loaded screen itself: its "preview_item"
// (UiPreviewItemKey), so a designer sees one item without a game list. Unset for other screens.
struct UiPreviewItem {
    static constexpr std::string_view ResourceName = "UiPreviewItem";

    std::optional<core::Json> Value;
};

inline constexpr std::string_view UiPreviewItemKey = "preview_item";
// A screen file's input mode (UiInputMode) and a menu's cancel action (UiScreenLayer::CancelAction).
inline constexpr std::string_view UiInputModeKey = "input_mode";
inline constexpr std::string_view UiCancelActionKey = "cancel_action";

// What a UiList template's "item" sources read: the kind of the list's array elements.
struct UiListItemKind {
    core::FieldKind ElementKind = core::FieldKind::Object;
};

// Each UiList template file's checked JSON, by path.
using UiListTemplates = std::unordered_map<std::string, core::Json>;

// The kind of the elements of a list source: an array field of a game resource.
[[nodiscard]] core::Result<core::FieldKind> FindListElementKind(const world::World* Game, const UiBindSource& Source);
// That every binding of an entity's components (a screen file's JSON) has a target component on the entity and a
// source that exists and fits it; Item is the list's item kind inside a template, null elsewhere.
[[nodiscard]] core::Result<void> CheckEntityBindings(
    const core::Json& Components,
    const world::World* Game,
    const UiListItemKind* Item
);
// Makes and removes list items so each UiList has one template copy per item of its array. Run by UiWorld::Update
// before the stages: spawning from a template file is a structural change no system view can queue.
void SyncListItems(world::World& Ui, const UiListTemplates& Templates, const world::World* Game);
// One copy of a template's entities, its root a child of Parent; the root, or an invalid id for an empty template.
[[nodiscard]] world::EntityId SpawnTemplate(world::World& Ui, const core::Json& Template, world::EntityId Parent);

// Where a Slider's parts sit in display pixels, in its Node's layout box (UiTransform not applied). The track runs
// across the content box (inside border and padding) at its middle; the thumb's center travels from TravelStart for
// TravelPixels, half a thumb in from each end, so the thumb never leaves the box.
struct SliderTrack {
    core::Vec2 Min{0.0f, 0.0f};
    core::Vec2 Size{0.0f, 0.0f};
    core::Vec2 TravelStart{0.0f, 0.0f};
    f32 TravelPixels = 0.0f;
    core::Vec2 ThumbSize{0.0f, 0.0f};
};

[[nodiscard]] SliderTrack PlaceSliderTrack(const NodeRuntimeComponent& Placed, const UiSliderStyle& Style, f32 Scale);

// The Node children Parent lays out and draws, in the order they were attached (World::ChildrenOf): none for a Text
// node, which measures its text instead. Layout, drawing and a Dropdown's options all walk the tree through this.
template <typename WorldType>
[[nodiscard]] std::vector<world::EntityId> LaidOutChildren(const WorldType& World, world::EntityId Parent) {
    std::vector<world::EntityId> Children;
    if (World.template Has<TextComponent>(Parent)) {
        return Children;
    }
    for (const world::EntityId Child : World.ChildrenOf(Parent)) {
        if (World.template Has<NodeComponent>(Child)) {
            Children.push_back(Child);
        }
    }
    return Children;
}

// True when Entity's ChildOf parent is a Node; a Node without one is the root of a tree.
template <typename WorldType>
[[nodiscard]] bool HasParentNode(const WorldType& World, world::EntityId Entity) {
    const auto* Parent = World.template TryGet<world::ChildOfComponent>(Entity);
    return Parent != nullptr && World.template Has<NodeComponent>(World.Resolve(Parent->Parent));
}

[[nodiscard]] core::Result<void> AddFocusSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddBindSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddLayoutSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddStackSystems(UiScheduler& Systems);
[[nodiscard]] core::Result<void> AddTransitionSystems(UiScheduler& Systems);

}  // namespace plana::ui
