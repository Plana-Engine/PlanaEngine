#include <yoga/Yoga.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "UiSystems.h"
#include "UiText.h"
#include "UiWriteKey.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::ui {

UiLayoutService::UiLayoutService()
    : Config(YGConfigNew()) {
    YGConfigSetPointScaleFactor(Config, 1.0f);
}

UiLayoutService::~UiLayoutService() {
    for (auto& [Key, Item] : Entries) {
        YGNodeRemoveAllChildren(Item.Node);
    }
    for (auto& [Key, Item] : Entries) {
        YGNodeFree(Item.Node);
    }
    YGConfigFree(Config);
}

UiLayoutService::Entry& UiLayoutService::Acquire(world::EntityId Entity) {
    auto [Found, Inserted] = Entries.try_emplace(Entity.Pack64());
    if (Inserted) {
        Found->second.Entity = Entity;
        Found->second.Node = YGNodeNewWithConfig(Config);
    }
    return Found->second;
}

void UiLayoutService::Prune(u64 SeenFrame) {
    std::vector<u64> Stale;
    for (const auto& [Key, Item] : Entries) {
        if (Item.SeenFrame != SeenFrame) {
            Stale.push_back(Key);
        }
    }
    for (const u64 Key : Stale) {
        YGNodeRef Node = Entries.at(Key).Node;
        YGNodeRemoveAllChildren(Node);
        if (YGNodeRef Owner = YGNodeGetOwner(Node); Owner != nullptr) {
            YGNodeRemoveChild(Owner, Node);
        }
        YGNodeFree(Node);
        Entries.erase(Key);
    }
}

namespace {

using LayoutWorld = world::SystemWorld<
    world::Reads<
        NodeComponent,
        world::ChildOfComponent,
        world::VisibilityComponent,
        UiScale,
        UiSafeArea,
        UiViewport,
        UiTime,
        TextComponent,
        TextRuntimeComponent,
        TextLayoutComponent,
        ScrollPositionComponent,
        UiStyles,
        UiWorldAnchorComponent,
        UiWorldView,
        GlobalZIndexComponent,
        PopupComponent,
        DropdownRuntimeComponent,
        MenuRuntimeComponent,
        TooltipComponent,
        InteractionRuntimeComponent,
        TabsComponent,
        TabPageComponent,
        UiListRuntimeComponent,
        UiFileOrder>,
    world::Writes<NodeRuntimeComponent, UiLayoutService, UiTextService>>;

// How Yoga takes one length of a node. KeyTypes names which one, such as a YGEdge.
template <typename... KeyTypes>
struct LengthSetters {
    void (*SetPixels)(YGNodeRef, KeyTypes..., float) = nullptr;
    void (*SetPercent)(YGNodeRef, KeyTypes..., float) = nullptr;
    void (*SetAuto)(YGNodeRef, KeyTypes...) = nullptr;
    f32 AutoPixels = YGUndefined;  // Auto for a length Yoga has no auto of
};

constexpr LengthSetters<> SetWidth{
    .SetPixels = &YGNodeStyleSetWidth,
    .SetPercent = &YGNodeStyleSetWidthPercent,
    .SetAuto = &YGNodeStyleSetWidthAuto,
};
constexpr LengthSetters<> SetHeight{
    .SetPixels = &YGNodeStyleSetHeight,
    .SetPercent = &YGNodeStyleSetHeightPercent,
    .SetAuto = &YGNodeStyleSetHeightAuto,
};
constexpr LengthSetters<> SetMinWidth{
    .SetPixels = &YGNodeStyleSetMinWidth,
    .SetPercent = &YGNodeStyleSetMinWidthPercent,
};
constexpr LengthSetters<> SetMinHeight{
    .SetPixels = &YGNodeStyleSetMinHeight,
    .SetPercent = &YGNodeStyleSetMinHeightPercent,
};
constexpr LengthSetters<> SetMaxWidth{
    .SetPixels = &YGNodeStyleSetMaxWidth,
    .SetPercent = &YGNodeStyleSetMaxWidthPercent,
};
constexpr LengthSetters<> SetMaxHeight{
    .SetPixels = &YGNodeStyleSetMaxHeight,
    .SetPercent = &YGNodeStyleSetMaxHeightPercent,
};
constexpr LengthSetters<> SetFlexBasis{
    .SetPixels = &YGNodeStyleSetFlexBasis,
    .SetPercent = &YGNodeStyleSetFlexBasisPercent,
    .SetAuto = &YGNodeStyleSetFlexBasisAuto,
};
constexpr LengthSetters<YGEdge> SetPosition{
    .SetPixels = &YGNodeStyleSetPosition,
    .SetPercent = &YGNodeStyleSetPositionPercent,
    .SetAuto = &YGNodeStyleSetPositionAuto,
};
constexpr LengthSetters<YGEdge> SetMargin{
    .SetPixels = &YGNodeStyleSetMargin,
    .SetPercent = &YGNodeStyleSetMarginPercent,
    .SetAuto = &YGNodeStyleSetMarginAuto,
};
constexpr LengthSetters<YGEdge> SetPadding{
    .SetPixels = &YGNodeStyleSetPadding,
    .SetPercent = &YGNodeStyleSetPaddingPercent,
    .AutoPixels = 0.0f,
};
constexpr LengthSetters<YGGutter> SetGap{
    .SetPixels = &YGNodeStyleSetGap,
    .SetPercent = &YGNodeStyleSetGapPercent,
    .AutoPixels = 0.0f,
};

template <typename... KeyTypes>
void SetLength(
    YGNodeRef Node,
    const LengthSetters<KeyTypes...>& Set,
    const UiLength& Value,
    f32 Factor,
    KeyTypes... Key
) {
    switch (Value.Kind) {
        case UiLength::Unit::Auto:
            if (Set.SetAuto != nullptr) {
                Set.SetAuto(Node, Key...);
            } else {
                Set.SetPixels(Node, Key..., Set.AutoPixels);
            }
            return;
        case UiLength::Unit::Px:
            Set.SetPixels(Node, Key..., Value.Value * Factor);
            return;
        case UiLength::Unit::Percent:
            Set.SetPercent(Node, Key..., Value.Value);
            return;
    }
}

YGAlign ToYoga(UiAlignItems Value) {
    switch (Value) {
        case UiAlignItems::Stretch:
            return YGAlignStretch;
        case UiAlignItems::FlexStart:
            return YGAlignFlexStart;
        case UiAlignItems::FlexEnd:
            return YGAlignFlexEnd;
        case UiAlignItems::Center:
            return YGAlignCenter;
        case UiAlignItems::Baseline:
            return YGAlignBaseline;
    }
    std::unreachable();
}

YGAlign ToYoga(UiAlignSelf Value) {
    switch (Value) {
        case UiAlignSelf::Auto:
            return YGAlignAuto;
        case UiAlignSelf::Stretch:
            return YGAlignStretch;
        case UiAlignSelf::FlexStart:
            return YGAlignFlexStart;
        case UiAlignSelf::FlexEnd:
            return YGAlignFlexEnd;
        case UiAlignSelf::Center:
            return YGAlignCenter;
        case UiAlignSelf::Baseline:
            return YGAlignBaseline;
    }
    std::unreachable();
}

YGAlign ToYoga(UiAlignContent Value) {
    switch (Value) {
        case UiAlignContent::FlexStart:
            return YGAlignFlexStart;
        case UiAlignContent::FlexEnd:
            return YGAlignFlexEnd;
        case UiAlignContent::Center:
            return YGAlignCenter;
        case UiAlignContent::Stretch:
            return YGAlignStretch;
        case UiAlignContent::SpaceBetween:
            return YGAlignSpaceBetween;
        case UiAlignContent::SpaceAround:
            return YGAlignSpaceAround;
        case UiAlignContent::SpaceEvenly:
            return YGAlignSpaceEvenly;
    }
    std::unreachable();
}

YGJustify ToYoga(UiJustifyContent Value) {
    switch (Value) {
        case UiJustifyContent::FlexStart:
            return YGJustifyFlexStart;
        case UiJustifyContent::FlexEnd:
            return YGJustifyFlexEnd;
        case UiJustifyContent::Center:
            return YGJustifyCenter;
        case UiJustifyContent::SpaceBetween:
            return YGJustifySpaceBetween;
        case UiJustifyContent::SpaceAround:
            return YGJustifySpaceAround;
        case UiJustifyContent::SpaceEvenly:
            return YGJustifySpaceEvenly;
    }
    std::unreachable();
}

YGFlexDirection ToYoga(UiFlexDirection Value) {
    switch (Value) {
        case UiFlexDirection::Row:
            return YGFlexDirectionRow;
        case UiFlexDirection::Column:
            return YGFlexDirectionColumn;
        case UiFlexDirection::RowReverse:
            return YGFlexDirectionRowReverse;
        case UiFlexDirection::ColumnReverse:
            return YGFlexDirectionColumnReverse;
    }
    std::unreachable();
}

YGWrap ToYoga(UiFlexWrap Value) {
    switch (Value) {
        case UiFlexWrap::NoWrap:
            return YGWrapNoWrap;
        case UiFlexWrap::Wrap:
            return YGWrapWrap;
        case UiFlexWrap::WrapReverse:
            return YGWrapWrapReverse;
    }
    std::unreachable();
}

void SetEdges(YGNodeRef Node, const LengthSetters<YGEdge>& Set, const UiEdges& Value, f32 Factor) {
    SetLength(Node, Set, Value.Left, Factor, YGEdgeLeft);
    SetLength(Node, Set, Value.Top, Factor, YGEdgeTop);
    SetLength(Node, Set, Value.Right, Factor, YGEdgeRight);
    SetLength(Node, Set, Value.Bottom, Factor, YGEdgeBottom);
}

void ApplyLengths(YGNodeRef Node, const NodeComponent& Style, f32 Factor) {
    const UiEdges Positions{.Left = Style.Left, .Right = Style.Right, .Top = Style.Top, .Bottom = Style.Bottom};
    SetEdges(Node, SetPosition, Positions, Factor);
    SetEdges(Node, SetMargin, Style.Margin, Factor);
    SetEdges(Node, SetPadding, Style.Padding, Factor);
    YGNodeStyleSetBorder(Node, YGEdgeLeft, Style.Border.LeftPixels * Factor);
    YGNodeStyleSetBorder(Node, YGEdgeTop, Style.Border.TopPixels * Factor);
    YGNodeStyleSetBorder(Node, YGEdgeRight, Style.Border.RightPixels * Factor);
    YGNodeStyleSetBorder(Node, YGEdgeBottom, Style.Border.BottomPixels * Factor);
    SetLength(Node, SetWidth, Style.Width, Factor);
    SetLength(Node, SetHeight, Style.Height, Factor);
    SetLength(Node, SetMinWidth, Style.MinWidth, Factor);
    SetLength(Node, SetMinHeight, Style.MinHeight, Factor);
    SetLength(Node, SetMaxWidth, Style.MaxWidth, Factor);
    SetLength(Node, SetMaxHeight, Style.MaxHeight, Factor);
    SetLength(Node, SetFlexBasis, Style.FlexBasis, Factor);
    SetLength(Node, SetGap, Style.RowGap, Factor, YGGutterRow);
    SetLength(Node, SetGap, Style.ColumnGap, Factor, YGGutterColumn);
}

void ApplyStyle(YGNodeRef Node, const NodeComponent& Style, f32 Factor) {
    YGNodeStyleSetDisplay(Node, Style.Display == UiDisplay::None ? YGDisplayNone : YGDisplayFlex);
    YGNodeStyleSetPositionType(
        Node,
        Style.PositionType == UiPositionType::Absolute ? YGPositionTypeAbsolute : YGPositionTypeRelative
    );
    YGNodeStyleSetFlexDirection(Node, ToYoga(Style.FlexDirection));
    YGNodeStyleSetFlexWrap(Node, ToYoga(Style.FlexWrap));
    YGNodeStyleSetFlexGrow(Node, Style.FlexGrowFactor);
    YGNodeStyleSetFlexShrink(Node, Style.FlexShrinkFactor);
    YGNodeStyleSetAlignItems(Node, ToYoga(Style.AlignItems));
    YGNodeStyleSetAlignSelf(Node, ToYoga(Style.AlignSelf));
    YGNodeStyleSetAlignContent(Node, ToYoga(Style.AlignContent));
    YGNodeStyleSetJustifyContent(Node, ToYoga(Style.JustifyContent));
    const bool Scrolls = Style.OverflowX == UiOverflow::Scroll || Style.OverflowY == UiOverflow::Scroll;
    const bool Clips = Style.OverflowX != UiOverflow::Visible || Style.OverflowY != UiOverflow::Visible;
    YGNodeStyleSetOverflow(Node, Scrolls ? YGOverflowScroll : (Clips ? YGOverflowHidden : YGOverflowVisible));
    ApplyLengths(Node, Style, Factor);
}

using LayoutEntry = UiLayoutService::Entry;

// Kept free inside the right border whether the bar shows or not, so rows do not change width when it comes and goes.
f32 ScrollBarRoomPixels(LayoutWorld& World, world::EntityId Entity, const NodeComponent& Style, f32 Factor) {
    const auto* Scroll = World.TryGet<ScrollPositionComponent>(Entity);
    const UiScrollBarStyle* Bar = Scroll != nullptr && Style.OverflowY == UiOverflow::Scroll
        ? World.GetResource<UiStyles>().FindScrollBar(Scroll->Bar)
        : nullptr;
    return Bar != nullptr ? Bar->WidthPixels * Factor : 0.0f;
}

bool IsUnselectedPage(LayoutWorld& World, world::EntityId Entity) {
    const auto* Page = World.TryGet<TabPageComponent>(Entity);
    const auto* Parent = Page != nullptr ? World.TryGet<world::ChildOfComponent>(Entity) : nullptr;
    const auto* Tabs = Parent != nullptr ? World.TryGet<TabsComponent>(Parent->Parent) : nullptr;
    return Tabs != nullptr && Tabs->Selected != Page->Name;
}

// Entities are visited in id order, and a new one takes the lowest free id. So children follow the order of their
// list's items, or of their file.
void SortChildren(LayoutWorld& World, const LayoutEntry& Parent, std::vector<LayoutEntry*>& Children) {
    std::unordered_map<u64, usize> RowPlaces;
    if (const auto* Rows = World.TryGet<UiListRuntimeComponent>(Parent.Entity); Rows != nullptr) {
        for (const world::EntityRef& Row : Rows->Items) {
            RowPlaces.emplace(World.Resolve(Row).Pack64(), RowPlaces.size());
        }
    }
    const std::unordered_map<u64, usize>& Places =
        RowPlaces.empty() ? World.GetResource<UiFileOrder>().PlaceOf : RowPlaces;
    std::ranges::stable_sort(Children, {}, [&Places](const LayoutEntry* Child) {
        const auto Found = Places.find(Child->Entity.Pack64());
        return Found != Places.end() ? Found->second : std::numeric_limits<usize>::max();
    });
}

void CollectTree(LayoutWorld& World, UiLayoutService& Layout, u64 Frame, f32 Factor) {
    for (LayoutEntry* Item : Layout.Nodes) {
        Item->Children.clear();
    }
    Layout.Nodes.clear();
    Layout.Roots.clear();
    World.Each<NodeComponent>([&](world::EntityId Entity, const NodeComponent& Authored) {
        UiLayoutService::Entry& Item = Layout.Acquire(Entity);
        Item.SeenFrame = Frame;
        NodeComponent Style = Authored;
        if (IsUnselectedPage(World, Entity)) {
            Style.Display = UiDisplay::None;
        }
        const f32 BarPixels = ScrollBarRoomPixels(World, Entity, Style, Factor);
        if (Item.StyleFactor != Factor || Item.ScrollBarPixels != BarPixels || Item.Style != Style) {
            ApplyStyle(Item.Node, Style, Factor);
            // A Yoga border, because it also holds absolute children (a virtual list's rows) back; padding does not.
            YGNodeStyleSetBorder(Item.Node, YGEdgeRight, (Style.Border.RightPixels * Factor) + BarPixels);
            Item.ScrollBarPixels = BarPixels;
            Item.Style = Style;
            Item.StyleFactor = Factor;
        }
        Layout.Nodes.push_back(&Item);
        const world::EntityId ParentEntity = ParentOf(World, Entity);
        if (ParentEntity.IsValid() && World.Has<NodeComponent>(ParentEntity)) {
            if (!World.Has<TextComponent>(ParentEntity)) {
                Layout.Acquire(ParentEntity).Children.push_back(&Item);
            }
        } else {
            Layout.Roots.push_back(&Item);
        }
    });
    for (LayoutEntry* Parent : Layout.Nodes) {
        SortChildren(World, *Parent, Parent->Children);
    }
}

void LinkChildren(const UiLayoutService& Layout) {
    std::vector<const LayoutEntry*> Changed;
    for (const LayoutEntry* Parent : Layout.Nodes) {
        const auto& Children = Parent->Children;
        bool Same = YGNodeGetChildCount(Parent->Node) == Children.size();
        for (usize Index = 0; Same && Index < Children.size(); ++Index) {
            Same = YGNodeGetChild(Parent->Node, Index) == Children[Index]->Node;
        }
        if (!Same) {
            YGNodeRemoveAllChildren(Parent->Node);
            Changed.push_back(Parent);
        }
    }
    for (const LayoutEntry* Parent : Changed) {
        if (!Parent->Children.empty()) {
            YGNodeSetMeasureFunc(Parent->Node, nullptr);  // a node that was a text; Yoga allows it no children
        }
        for (usize Index = 0; Index < Parent->Children.size(); ++Index) {
            YGNodeInsertChild(Parent->Node, Parent->Children[Index]->Node, Index);
        }
    }
}

YGSize MeasureText(YGNodeConstRef Node, float Width, YGMeasureMode WidthMode, float, YGMeasureMode) {
    const auto* Item = static_cast<const UiTextService::Entry*>(YGNodeGetContext(Node));
    if (Item == nullptr || Item->Measured.EmPixels <= 0.0f) {
        return YGSize{.width = 0.0f, .height = 0.0f};
    }
    // Yoga measures an absolute node before it applies the node's max width, which would leave the height of one line.
    if (const YGValue Most = YGNodeStyleGetMaxWidth(Node);
        Most.unit == YGUnitPoint && WidthMode != YGMeasureModeExactly) {
        const f32 Inset = YGNodeLayoutGetPadding(Node, YGEdgeLeft) + YGNodeLayoutGetPadding(Node, YGEdgeRight) +
            YGNodeLayoutGetBorder(Node, YGEdgeLeft) + YGNodeLayoutGetBorder(Node, YGEdgeRight);
        const f32 MostText = std::max(Most.value - Inset, 0.0f);
        Width = WidthMode == YGMeasureModeUndefined ? MostText : std::min(Width, MostText);
        WidthMode = YGMeasureModeAtMost;
    }
    const f32 MaxWidthEm =
        WidthMode == YGMeasureModeUndefined ? std::numeric_limits<f32>::infinity() : Width / Item->Measured.EmPixels;
    const std::vector<UiTextLine> Lines = BreakTextLines(Item->Shaped, MaxWidthEm, Item->Measured.LineBreak);
    f32 WidestEm = 0.0f;
    for (const UiTextLine& Line : Lines) {
        WidestEm = std::max(WidestEm, Line.WidthEm);
    }
    f32 TextWidth = std::ceil(WidestEm * Item->Measured.EmPixels);
    if (WidthMode == YGMeasureModeExactly) {
        TextWidth = Width;
    } else if (WidthMode == YGMeasureModeAtMost) {
        TextWidth = std::min(TextWidth, Width);
    }
    return YGSize{
        .width = TextWidth,
        .height = std::ceil(static_cast<f32>(Lines.size()) * Item->Measured.LineHeightPixels)
    };
}

const UiTextStyle* FindShownTextStyle(LayoutWorld& World, world::EntityId Entity, UiTextService& Text) {
    const auto* Source = World.TryGet<TextComponent>(Entity);
    if (Source == nullptr || !World.Has<TextRuntimeComponent>(Entity)) {
        return nullptr;
    }
    const UiTextStyle* Style = World.GetResource<UiStyles>().FindText(Source->Style);
    if (Style == nullptr && Text.ReportOnce("text style", Source->Style)) {
        PLANA_LOG_ERROR("Text style '{}' does not exist; the text is not shown", Source->Style.GetText());
    }
    return Style;
}

void ApplyTextMeasures(LayoutWorld& World, UiLayoutService& Layout, UiTextService& Text, u64 Frame, f32 Factor) {
    for (const LayoutEntry* Entry : Layout.Nodes) {
        YGNodeRef Node = Entry->Node;
        const UiTextStyle* Style = FindShownTextStyle(World, Entry->Entity, Text);
        if (Style == nullptr) {
            if (YGNodeHasMeasureFunc(Node)) {
                YGNodeSetMeasureFunc(Node, nullptr);
                YGNodeSetContext(Node, nullptr);
            }
            continue;
        }
        const std::string& String = World.Get<TextRuntimeComponent>(Entry->Entity).String;
        const auto* TextLayout = World.TryGet<TextLayoutComponent>(Entry->Entity);
        UiTextService::Entry& Item = Text.Shape(Entry->Entity, String, Style->Font, Frame);
        const f32 EmPixels = Style->SizePixels * Factor;
        const UiTextService::Measure Wanted{
            .ShapeRevision = Item.ShapeRevision,
            .EmPixels = EmPixels,
            .LineHeightPixels = EmPixels * Style->LineHeightFactor,
            .LineBreak = TextLayout != nullptr ? TextLayout->LineBreak : UiLineBreak::WordOrCharacter,
        };
        if (YGNodeGetContext(Node) != &Item || !YGNodeHasMeasureFunc(Node) || Item.Measured != Wanted) {
            Item.Measured = Wanted;
            YGNodeSetContext(Node, &Item);
            YGNodeSetMeasureFunc(Node, &MeasureText);
            YGNodeMarkDirty(Node);
        }
    }
    Text.Prune(Frame);
}

bool IsShownBy(const world::VisibilityComponent* Visibility, bool ParentShown) {
    if (Visibility == nullptr) {
        return ParentShown;
    }
    switch (Visibility->Value) {
        case world::Visibility::Inherited:
            return ParentShown;
        case world::Visibility::Visible:
            return true;
        case world::Visibility::Hidden:
            return false;
    }
    std::unreachable();
}

struct PlaceFrame {
    const LayoutEntry* Item = nullptr;
    core::Vec2 ParentPositionPixels{0.0f, 0.0f};
    core::Vec2 ClipMinPixels{0.0f, 0.0f};
    core::Vec2 ClipMaxPixels{0.0f, 0.0f};
    bool ParentShown = true;
    bool ParentDisplayed = true;
};

core::Vec2 MeasureContent(const LayoutEntry& Item) {
    YGNodeRef Node = Item.Node;
    core::Vec2 Far{0.0f, 0.0f};
    for (const LayoutEntry* Child : Item.Children) {
        YGNodeRef ChildNode = Child->Node;
        if (YGNodeStyleGetDisplay(ChildNode) == YGDisplayNone) {
            continue;
        }
        Far.x = std::max(
            Far.x,
            YGNodeLayoutGetLeft(ChildNode) + YGNodeLayoutGetWidth(ChildNode) +
                YGNodeLayoutGetMargin(ChildNode, YGEdgeRight)
        );
        Far.y = std::max(
            Far.y,
            YGNodeLayoutGetTop(ChildNode) + YGNodeLayoutGetHeight(ChildNode) +
                YGNodeLayoutGetMargin(ChildNode, YGEdgeBottom)
        );
    }
    return core::Vec2{
        Far.x - YGNodeLayoutGetBorder(Node, YGEdgeLeft) + YGNodeLayoutGetPadding(Node, YGEdgeRight),
        Far.y - YGNodeLayoutGetBorder(Node, YGEdgeTop) + YGNodeLayoutGetPadding(Node, YGEdgeBottom),
    };
}

void ClipChildren(const NodeComponent& Style, const NodeRuntimeComponent& Placed, PlaceFrame& Child) {
    const core::Vec2 PaddingMin = Placed.PositionPixels + core::Vec2{Placed.BorderPixels.x, Placed.BorderPixels.y};
    const core::Vec2 PaddingMax =
        Placed.PositionPixels + Placed.SizePixels - core::Vec2{Placed.BorderPixels.z, Placed.BorderPixels.w};
    if (Style.OverflowX != UiOverflow::Visible) {
        Child.ClipMinPixels.x = std::max(Child.ClipMinPixels.x, PaddingMin.x);
        Child.ClipMaxPixels.x = std::min(Child.ClipMaxPixels.x, PaddingMax.x);
    }
    if (Style.OverflowY != UiOverflow::Visible) {
        Child.ClipMinPixels.y = std::max(Child.ClipMinPixels.y, PaddingMin.y);
        Child.ClipMaxPixels.y = std::min(Child.ClipMaxPixels.y, PaddingMax.y);
    }
}

core::Vec2 ApplyScroll(
    const NodeComponent& Style,
    const NodeRuntimeComponent& Placed,
    const ScrollPositionComponent* Scroll,
    f32 Factor
) {
    if (Scroll == nullptr) {
        return core::Vec2{0.0f, 0.0f};
    }
    const core::Vec2 Visible = Placed.SizePixels -
        core::Vec2{Placed.BorderPixels.x + Placed.BorderPixels.z, Placed.BorderPixels.y + Placed.BorderPixels.w};
    const core::Vec2 Reach = glm::max(Placed.ContentSizePixels - Visible, core::Vec2{0.0f, 0.0f});
    const core::Vec2 Wanted = Scroll->OffsetPixels * Factor;
    return core::Vec2{
        Style.OverflowX == UiOverflow::Scroll ? std::clamp(Wanted.x, 0.0f, Reach.x) : 0.0f,
        Style.OverflowY == UiOverflow::Scroll ? std::clamp(Wanted.y, 0.0f, Reach.y) : 0.0f,
    };
}

std::optional<core::Vec2> ProjectAnchor(
    const UiWorldAnchorComponent& Anchor,
    const UiWorldView& View,
    core::Vec2 DisplayPixels
) {
    if (!View.Present) {
        return std::nullopt;
    }
    const core::Vec3 Offset{Anchor.Position.OffsetFrom(View.CameraPosition)};
    if (Anchor.MaxDistanceM > 0.0f && glm::length(Offset) > Anchor.MaxDistanceM) {
        return std::nullopt;
    }
    const core::Vec4 Clip = View.CameraRelativeViewProjection * core::Vec4{Offset, 1.0f};
    if (!(Clip.w > 0.0f) || Clip.z < 0.0f) {
        return std::nullopt;
    }
    const core::Vec2 Ndc{Clip.x / Clip.w, Clip.y / Clip.w};
    return core::Vec2{(Ndc.x + 1.0f) * 0.5f * DisplayPixels.x, (1.0f - Ndc.y) * 0.5f * DisplayPixels.y};
}

bool IsOpened(LayoutWorld& World, world::EntityId Entity) {
    const world::EntityId Parent = ParentOf(World, Entity);
    if (World.Has<TooltipComponent>(Entity)) {
        const auto* Pointed = World.TryGet<InteractionRuntimeComponent>(Parent);
        return Pointed != nullptr && Pointed->Value == UiInteraction::Hovered;
    }
    if (World.Has<PopupComponent>(Entity)) {
        const auto* Dropdown = World.TryGet<DropdownRuntimeComponent>(Parent);
        const auto* Menu = World.TryGet<MenuRuntimeComponent>(Parent);
        return (Dropdown != nullptr && Dropdown->Open) || (Menu != nullptr && Menu->Open);
    }
    return true;
}

core::Vec2 ContentSize(LayoutWorld& World, const LayoutEntry& Item, const NodeRuntimeComponent& Placed, f32 Factor) {
    core::Vec2 Size = MeasureContent(Item);
    const auto* Rows = World.TryGet<UiListRuntimeComponent>(Item.Entity);
    if (Rows != nullptr && Rows->RowHeightPixels > 0.0f) {
        const f32 AllRows = static_cast<f32>(Rows->ItemCount) * Rows->RowHeightPixels * Factor;
        Size.y = Placed.PaddingPixels.y + AllRows + Placed.PaddingPixels.w;
    }
    return Size;
}

// Where a node goes, or empty when it is anchored to a world position out of view.
std::optional<core::Vec2> NodePosition(
    LayoutWorld& World,
    const LayoutEntry& Item,
    core::Vec2 ParentPositionPixels,
    core::Vec2 SizePixels,
    core::Vec2 DisplayPixels
) {
    core::Vec2 Position =
        ParentPositionPixels + core::Vec2{YGNodeLayoutGetLeft(Item.Node), YGNodeLayoutGetTop(Item.Node)};
    if (const auto* Anchor = World.TryGet<UiWorldAnchorComponent>(Item.Entity); Anchor != nullptr) {
        const std::optional<core::Vec2> Seen = ProjectAnchor(*Anchor, World.GetResource<UiWorldView>(), DisplayPixels);
        if (!Seen.has_value()) {
            return std::nullopt;
        }
        Position = *Seen - (SizePixels * 0.5f);
    }
    if (World.Has<TooltipComponent>(Item.Entity)) {
        Position = glm::max(glm::min(Position, DisplayPixels - SizePixels), core::Vec2{0.0f, 0.0f});
    }
    return Position;
}

// Writes where the node goes and returns the frame of its children.
PlaceFrame PlaceNode(
    LayoutWorld& World,
    const PlaceFrame& Frame,
    NodeRuntimeComponent& Placed,
    core::Vec2 DisplayPixels,
    f32 Factor
) {
    const LayoutEntry& Item = *Frame.Item;
    const NodeComponent& Style = Item.Style;
    YGNodeRef Node = Item.Node;
    const bool LeavesClip = World.Has<GlobalZIndexComponent>(Item.Entity);
    const bool Displayed = Frame.ParentDisplayed && Style.Display == UiDisplay::Flex;
    Placed.SizePixels = core::Vec2{YGNodeLayoutGetWidth(Node), YGNodeLayoutGetHeight(Node)};
    const std::optional<core::Vec2> Position =
        NodePosition(World, Item, Frame.ParentPositionPixels, Placed.SizePixels, DisplayPixels);
    Placed.PositionPixels =
        Position.value_or(Frame.ParentPositionPixels + core::Vec2{YGNodeLayoutGetLeft(Node), YGNodeLayoutGetTop(Node)});
    Placed.BorderPixels = core::Vec4{
        YGNodeLayoutGetBorder(Node, YGEdgeLeft),
        YGNodeLayoutGetBorder(Node, YGEdgeTop),
        YGNodeLayoutGetBorder(Node, YGEdgeRight) - Item.ScrollBarPixels,
        YGNodeLayoutGetBorder(Node, YGEdgeBottom),
    };
    Placed.PaddingPixels = core::Vec4{
        YGNodeLayoutGetPadding(Node, YGEdgeLeft),
        YGNodeLayoutGetPadding(Node, YGEdgeTop),
        YGNodeLayoutGetPadding(Node, YGEdgeRight),
        YGNodeLayoutGetPadding(Node, YGEdgeBottom),
    };
    Placed.BorderRadiusPixels = Style.BorderRadiusPixels * Factor;
    Placed.Shown = Displayed && Position.has_value() && IsOpened(World, Item.Entity) &&
        IsShownBy(World.TryGet<world::VisibilityComponent>(Item.Entity), Frame.ParentShown);
    Placed.ClipMinPixels = LeavesClip ? core::Vec2{0.0f, 0.0f} : Frame.ClipMinPixels;
    Placed.ClipMaxPixels = LeavesClip ? DisplayPixels : Frame.ClipMaxPixels;
    Placed.ContentSizePixels = ContentSize(World, Item, Placed, Factor);
    Placed.ScrollOffsetPixels = ApplyScroll(Style, Placed, World.TryGet<ScrollPositionComponent>(Item.Entity), Factor);
    PlaceFrame Children{
        .ParentPositionPixels = Placed.PositionPixels - Placed.ScrollOffsetPixels,
        .ClipMinPixels = Placed.ClipMinPixels,
        .ClipMaxPixels = Placed.ClipMaxPixels,
        .ParentShown = Placed.Shown,
        .ParentDisplayed = Displayed,
    };
    ClipChildren(Style, Placed, Children);
    return Children;
}

void PlaceTree(LayoutWorld& World, const LayoutEntry* Root, core::Vec2 Origin, core::Vec2 DisplayPixels, f32 Factor) {
    std::vector<PlaceFrame> Stack{
        PlaceFrame{.Item = Root, .ParentPositionPixels = Origin, .ClipMaxPixels = DisplayPixels},
    };
    while (!Stack.empty()) {
        const PlaceFrame Frame = Stack.back();
        Stack.pop_back();
        auto* Placed = World.TryGet<NodeRuntimeComponent>(Frame.Item->Entity);
        if (Placed == nullptr) {
            continue;
        }
        PlaceFrame ChildFrame = PlaceNode(World, Frame, *Placed, DisplayPixels, Factor);
        for (const LayoutEntry* Child : std::views::reverse(Frame.Item->Children)) {
            ChildFrame.Item = Child;
            Stack.push_back(ChildFrame);
        }
    }
}

void LayoutSystem(LayoutWorld& World) {
    PLANA_PROFILE_SCOPE("ui.layout");
    UiLayoutService& Layout = World.GetResource<UiLayoutService>();
    const UiScale& Scale = World.GetResource<UiScale>();
    const UiSafeArea& SafeArea = World.GetResource<UiSafeArea>();
    const UiViewport& Display = World.GetResource<UiViewport>();
    const u64 Frame = World.GetResource<UiTime>().Frame + 1u;

    CollectTree(World, Layout, Frame, Scale.Factor);
    Layout.Prune(Frame);
    LinkChildren(Layout);
    ApplyTextMeasures(World, Layout, World.GetResource<UiTextService>(), Frame, Scale.Factor);

    const core::Vec2 Origin{SafeArea.LeftPixels, SafeArea.TopPixels};
    const f32 AvailableWidth =
        std::max(0.0f, static_cast<f32>(Display.WidthPixels) - SafeArea.LeftPixels - SafeArea.RightPixels);
    const f32 AvailableHeight =
        std::max(0.0f, static_cast<f32>(Display.HeightPixels) - SafeArea.TopPixels - SafeArea.BottomPixels);
    for (const LayoutEntry* Root : Layout.Roots) {
        YGNodeCalculateLayout(Root->Node, AvailableWidth, AvailableHeight, YGDirectionLTR);
        PlaceTree(
            World,
            Root,
            Origin,
            core::Vec2{static_cast<f32>(Display.WidthPixels), static_cast<f32>(Display.HeightPixels)},
            Scale.Factor
        );
    }
}

}  // namespace

core::Result<void> AddLayoutSystems(UiScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem<UiStage>({.Name = "ui.layout", .Stage = UiStage::Layout}, &LayoutSystem, UiWrite)
    );
}

}  // namespace plana::ui
