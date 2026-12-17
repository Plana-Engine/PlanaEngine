// ui.layout: Yoga flexbox layout of every Node into its NodeRuntimeComponent.

#include <yoga/Yoga.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>
#include <unordered_map>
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
    // Lengths reach Yoga in display pixels, so whole-pixel rounding keeps edges crisp at every UiScale.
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
        Found->second.Node = YGNodeNewWithConfig(Config);
    }
    return Found->second;
}

UiLayoutService::Entry* UiLayoutService::Find(world::EntityId Entity) noexcept {
    const auto Found = Entries.find(Entity.Pack64());
    return Found == Entries.end() ? nullptr : &Found->second;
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
        UiListRuntimeComponent>,
    world::Writes<NodeRuntimeComponent, UiLayoutService, UiTextService>>;

constexpr std::array<YGEdge, 4> Edges = {YGEdgeLeft, YGEdgeTop, YGEdgeRight, YGEdgeBottom};

template <typename PixelsSetter, typename PercentSetter, typename AutoSetter>
void SetLength(const UiLength& Value, f32 Factor, PixelsSetter&& Pixels, PercentSetter&& Percent, AutoSetter&& Auto) {
    switch (Value.Kind) {
        case UiLength::Unit::Auto:
            Auto();
            return;
        case UiLength::Unit::Px:
            Pixels(Value.Value * Factor);
            return;
        case UiLength::Unit::Percent:
            Percent(Value.Value);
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
    return YGAlignStretch;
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
    return YGAlignAuto;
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
    return YGAlignFlexStart;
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
    return YGJustifyFlexStart;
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
    return YGFlexDirectionRow;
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
    return YGWrapNoWrap;
}

std::array<const UiLength*, 4> EdgeValues(const UiEdges& Value) {
    return {&Value.Left, &Value.Top, &Value.Right, &Value.Bottom};
}

void ApplyEdges(YGNodeRef Node, const NodeComponent& Style, f32 Factor) {
    const std::array<const UiLength*, 4> Positions = {&Style.Left, &Style.Top, &Style.Right, &Style.Bottom};
    const std::array<const UiLength*, 4> Margins = EdgeValues(Style.Margin);
    const std::array<const UiLength*, 4> Paddings = EdgeValues(Style.Padding);
    const std::array<f32, 4> Borders = {
        Style.Border.LeftPixels,
        Style.Border.TopPixels,
        Style.Border.RightPixels,
        Style.Border.BottomPixels,
    };
    for (usize Index = 0; Index < Edges.size(); ++Index) {
        const YGEdge Edge = Edges[Index];
        SetLength(
            *Positions[Index],
            Factor,
            [&](f32 Pixels) {
                YGNodeStyleSetPosition(Node, Edge, Pixels);
            },
            [&](f32 Percent) {
                YGNodeStyleSetPositionPercent(Node, Edge, Percent);
            },
            [&] {
                YGNodeStyleSetPositionAuto(Node, Edge);
            }
        );
        SetLength(
            *Margins[Index],
            Factor,
            [&](f32 Pixels) {
                YGNodeStyleSetMargin(Node, Edge, Pixels);
            },
            [&](f32 Percent) {
                YGNodeStyleSetMarginPercent(Node, Edge, Percent);
            },
            [&] {
                YGNodeStyleSetMarginAuto(Node, Edge);
            }
        );
        SetLength(
            *Paddings[Index],
            Factor,
            [&](f32 Pixels) {
                YGNodeStyleSetPadding(Node, Edge, Pixels);
            },
            [&](f32 Percent) {
                YGNodeStyleSetPaddingPercent(Node, Edge, Percent);
            },
            [&] {
                YGNodeStyleSetPadding(Node, Edge, 0.0f);
            }
        );
        YGNodeStyleSetBorder(Node, Edge, Borders[Index] * Factor);
    }
}

void ApplySizes(YGNodeRef Node, const NodeComponent& Style, f32 Factor) {
    SetLength(
        Style.Width,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetWidth(Node, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetWidthPercent(Node, Percent);
        },
        [&] {
            YGNodeStyleSetWidthAuto(Node);
        }
    );
    SetLength(
        Style.Height,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetHeight(Node, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetHeightPercent(Node, Percent);
        },
        [&] {
            YGNodeStyleSetHeightAuto(Node);
        }
    );
    SetLength(
        Style.MinWidth,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetMinWidth(Node, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetMinWidthPercent(Node, Percent);
        },
        [&] {
            YGNodeStyleSetMinWidth(Node, YGUndefined);
        }
    );
    SetLength(
        Style.MinHeight,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetMinHeight(Node, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetMinHeightPercent(Node, Percent);
        },
        [&] {
            YGNodeStyleSetMinHeight(Node, YGUndefined);
        }
    );
    SetLength(
        Style.MaxWidth,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetMaxWidth(Node, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetMaxWidthPercent(Node, Percent);
        },
        [&] {
            YGNodeStyleSetMaxWidth(Node, YGUndefined);
        }
    );
    SetLength(
        Style.MaxHeight,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetMaxHeight(Node, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetMaxHeightPercent(Node, Percent);
        },
        [&] {
            YGNodeStyleSetMaxHeight(Node, YGUndefined);
        }
    );
    SetLength(
        Style.FlexBasis,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetFlexBasis(Node, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetFlexBasisPercent(Node, Percent);
        },
        [&] {
            YGNodeStyleSetFlexBasisAuto(Node);
        }
    );
    SetLength(
        Style.RowGap,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetGap(Node, YGGutterRow, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetGapPercent(Node, YGGutterRow, Percent);
        },
        [&] {
            YGNodeStyleSetGap(Node, YGGutterRow, 0.0f);
        }
    );
    SetLength(
        Style.ColumnGap,
        Factor,
        [&](f32 Pixels) {
            YGNodeStyleSetGap(Node, YGGutterColumn, Pixels);
        },
        [&](f32 Percent) {
            YGNodeStyleSetGapPercent(Node, YGGutterColumn, Percent);
        },
        [&] {
            YGNodeStyleSetGap(Node, YGGutterColumn, 0.0f);
        }
    );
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
    ApplyEdges(Node, Style, Factor);
    ApplySizes(Node, Style, Factor);
}

// Whether Yoga's children of Node are Wanted, in order.
bool HasChildren(YGNodeRef Node, const std::vector<YGNodeRef>& Wanted) {
    if (YGNodeGetChildCount(Node) != Wanted.size()) {
        return false;
    }
    for (usize Index = 0; Index < Wanted.size(); ++Index) {
        if (YGNodeGetChild(Node, Index) != Wanted[Index]) {
            return false;
        }
    }
    return true;
}

struct LayoutTree {
    std::vector<world::EntityId> Roots;
    std::unordered_map<u64, std::vector<world::EntityId>> Children;
};

// A TabPage its Tabs does not show: it takes no room.
bool IsUnselectedPage(LayoutWorld& World, world::EntityId Entity) {
    const auto* Page = World.TryGet<TabPageComponent>(Entity);
    const auto* Parent = Page != nullptr ? World.TryGet<world::ChildOfComponent>(Entity) : nullptr;
    const auto* Tabs = Parent != nullptr ? World.TryGet<TabsComponent>(Parent->Parent) : nullptr;
    return Tabs != nullptr && Tabs->Selected != Page->Name;
}

// Gives every Node its Yoga node and current style, and collects the tree (a Node whose parent holds no Node is a
// root).
LayoutTree CollectTree(LayoutWorld& World, UiLayoutService& Layout, u64 Frame, f32 Factor) {
    LayoutTree Tree;
    World.Each<NodeComponent>([&](world::EntityId Entity, const NodeComponent& Authored) {
        UiLayoutService::Entry& Item = Layout.Acquire(Entity);
        Item.SeenFrame = Frame;
        NodeComponent Style = Authored;
        if (IsUnselectedPage(World, Entity)) {
            Style.Display = UiDisplay::None;
        }
        if (Item.StyleFactor != Factor || !(Item.Style == Style)) {
            ApplyStyle(Item.Node, Style, Factor);
            Item.Style = Style;
            Item.StyleFactor = Factor;
        }
        Tree.Children.try_emplace(Entity.Pack64());
        const auto* Parent = World.TryGet<world::ChildOfComponent>(Entity);
        const world::EntityId ParentEntity = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
        if (ParentEntity.IsValid() && World.Has<NodeComponent>(ParentEntity)) {
            if (!World.Has<TextComponent>(ParentEntity)) {
                Tree.Children[ParentEntity.Pack64()].push_back(Entity);
            }
        } else {
            Tree.Roots.push_back(Entity);
        }
    });
    return Tree;
}

// Makes Yoga's parent links match Tree, touching only the parents whose children changed.
void LinkChildren(UiLayoutService& Layout, const LayoutTree& Tree) {
    std::vector<std::pair<YGNodeRef, std::vector<YGNodeRef>>> Changed;
    for (const auto& [ParentKey, ChildEntities] : Tree.Children) {
        std::vector<YGNodeRef> Wanted;
        Wanted.reserve(ChildEntities.size());
        for (const world::EntityId Child : ChildEntities) {
            Wanted.push_back(Layout.Find(Child)->Node);
        }
        YGNodeRef Parent = Layout.Find(world::EntityId::Unpack64(ParentKey))->Node;
        if (!HasChildren(Parent, Wanted)) {
            Changed.emplace_back(Parent, std::move(Wanted));
        }
    }
    for (const auto& [Parent, Wanted] : Changed) {
        YGNodeRemoveAllChildren(Parent);
    }
    for (const world::EntityId Root : Tree.Roots) {
        YGNodeRef Node = Layout.Find(Root)->Node;
        if (YGNodeRef Owner = YGNodeGetOwner(Node); Owner != nullptr) {
            YGNodeRemoveChild(Owner, Node);
        }
    }
    for (const auto& [Parent, Wanted] : Changed) {
        for (usize Index = 0; Index < Wanted.size(); ++Index) {
            if (YGNodeRef Owner = YGNodeGetOwner(Wanted[Index]); Owner != nullptr) {
                YGNodeRemoveChild(Owner, Wanted[Index]);
            }
            YGNodeInsertChild(Parent, Wanted[Index], Index);
        }
    }
}

// Yoga's size of a Text node: its text broken into lines no wider than the width Yoga offers.
YGSize MeasureText(YGNodeConstRef Node, float Width, YGMeasureMode WidthMode, float, YGMeasureMode) {
    const auto* Item = static_cast<const UiTextService::Entry*>(YGNodeGetContext(Node));
    if (Item == nullptr || Item->EmPixels <= 0.0f) {
        return YGSize{.width = 0.0f, .height = 0.0f};
    }
    const f32 MaxWidthEm =
        WidthMode == YGMeasureModeUndefined ? std::numeric_limits<f32>::infinity() : Width / Item->EmPixels;
    const std::vector<UiTextLine> Lines = BreakTextLines(Item->Shaped, MaxWidthEm, Item->LineBreak);
    f32 WidestEm = 0.0f;
    for (const UiTextLine& Line : Lines) {
        WidestEm = std::max(WidestEm, Line.WidthEm);
    }
    f32 TextWidth = std::ceil(WidestEm * Item->EmPixels);
    if (WidthMode == YGMeasureModeExactly) {
        TextWidth = Width;
    } else if (WidthMode == YGMeasureModeAtMost) {
        TextWidth = std::min(TextWidth, Width);
    }
    return YGSize{.width = TextWidth, .height = std::ceil(static_cast<f32>(Lines.size()) * Item->LineHeightPixels)};
}

// Shapes every Text's string and gives its Yoga node the measure function (after LinkChildren: a measured node has no
// children). A changed string, size or line break makes Yoga measure it again.
void ApplyTextMeasures(LayoutWorld& World, UiLayoutService& Layout, UiTextService& Text, u64 Frame, f32 Factor) {
    World.Each<NodeComponent>([&](world::EntityId Entity, const NodeComponent&) {
        YGNodeRef Node = Layout.Find(Entity)->Node;
        const auto* Resolved = World.TryGet<TextRuntimeComponent>(Entity);
        if (Resolved == nullptr) {
            if (YGNodeHasMeasureFunc(Node)) {
                YGNodeSetMeasureFunc(Node, nullptr);
                YGNodeSetContext(Node, nullptr);
            }
            return;
        }
        const TextComponent* Source = World.TryGet<TextComponent>(Entity);
        const UiTextStyle* Style = Source != nullptr ? World.GetResource<UiStyles>().FindText(Source->Style) : nullptr;
        if (Style == nullptr) {
            if (Source != nullptr && Text.ReportOnce("text style", Source->Style)) {
                PLANA_LOG_ERROR("Text style '{}' does not exist; the text is not shown", Source->Style.GetText());
            }
            if (YGNodeHasMeasureFunc(Node)) {
                YGNodeSetMeasureFunc(Node, nullptr);
                YGNodeSetContext(Node, nullptr);
            }
            return;
        }
        const auto* TextLayout = World.TryGet<TextLayoutComponent>(Entity);
        const UiTextStyle& UsedFont = *Style;
        UiTextService::Entry& Item = Text.Shape(Entity, Resolved->String, UsedFont.Font, Frame);
        const u64 Revision = Item.ShapeRevision;
        const f32 EmPixels = UsedFont.SizePixels * Factor;
        const f32 LineHeightPixels = EmPixels * UsedFont.LineHeightFactor;
        const UiLineBreak LineBreak = TextLayout != nullptr ? TextLayout->LineBreak : UiLineBreak::WordOrCharacter;
        const bool Changed = YGNodeGetContext(Node) != &Item || !YGNodeHasMeasureFunc(Node) ||
            Item.MeasuredShapeRevision != Revision || Item.EmPixels != EmPixels ||
            Item.LineHeightPixels != LineHeightPixels || Item.LineBreak != LineBreak;
        Item.EmPixels = EmPixels;
        Item.LineHeightPixels = LineHeightPixels;
        Item.LineBreak = LineBreak;
        Item.MeasuredShapeRevision = Revision;
        if (Changed) {
            YGNodeSetContext(Node, &Item);
            YGNodeSetMeasureFunc(Node, &MeasureText);
            YGNodeMarkDirty(Node);
        }
    });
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
    return ParentShown;
}

struct PlaceFrame {
    world::EntityId Entity{};
    core::Vec2 ParentPositionPixels{0.0f, 0.0f};
    core::Vec2 ClipMinPixels{0.0f, 0.0f};
    core::Vec2 ClipMaxPixels{0.0f, 0.0f};
    bool ParentShown = true;
    bool ParentDisplayed = true;
};

core::Vec2 MeasureContent(const LayoutTree& Tree, UiLayoutService& Layout, world::EntityId Entity, YGNodeRef Node) {
    core::Vec2 Far{0.0f, 0.0f};
    for (const world::EntityId Child : Tree.Children.at(Entity.Pack64())) {
        YGNodeRef ChildNode = Layout.Find(Child)->Node;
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

// Whether a Popup's Dropdown or Menu is open and a Tooltip's Button is pointed at; true for every other Node.
bool IsOpened(LayoutWorld& World, world::EntityId Entity) {
    const bool Popup = World.Has<PopupComponent>(Entity);
    const bool Tooltip = World.Has<TooltipComponent>(Entity);
    if (!Popup && !Tooltip) {
        return true;
    }
    const auto* Parent = World.TryGet<world::ChildOfComponent>(Entity);
    if (Parent == nullptr) {
        return false;
    }
    if (Tooltip) {
        const auto* Pointed = World.TryGet<InteractionRuntimeComponent>(Parent->Parent);
        return Pointed != nullptr && Pointed->Value == UiInteraction::Hovered;
    }
    const auto* Dropdown = World.TryGet<DropdownRuntimeComponent>(Parent->Parent);
    const auto* Menu = World.TryGet<MenuRuntimeComponent>(Parent->Parent);
    return (Dropdown != nullptr && Dropdown->Open) || (Menu != nullptr && Menu->Open);
}

void PlaceTree(
    LayoutWorld& World,
    UiLayoutService& Layout,
    const LayoutTree& Tree,
    world::EntityId Root,
    core::Vec2 Origin,
    core::Vec2 DisplayPixels,
    f32 Factor
) {
    std::vector<PlaceFrame> Stack{
        PlaceFrame{.Entity = Root, .ParentPositionPixels = Origin, .ClipMaxPixels = DisplayPixels},
    };
    while (!Stack.empty()) {
        PlaceFrame Frame = Stack.back();
        Stack.pop_back();
        if (World.Has<GlobalZIndexComponent>(Frame.Entity)) {
            Frame.ClipMinPixels = core::Vec2{0.0f, 0.0f};
            Frame.ClipMaxPixels = DisplayPixels;
        }
        YGNodeRef Node = Layout.Find(Frame.Entity)->Node;
        const NodeComponent* Style = World.TryGet<NodeComponent>(Frame.Entity);
        auto* Placed = World.TryGet<NodeRuntimeComponent>(Frame.Entity);
        if (Style == nullptr || Placed == nullptr) {
            continue;
        }
        const bool Displayed =
            Frame.ParentDisplayed && Style->Display == UiDisplay::Flex && !IsUnselectedPage(World, Frame.Entity);
        Placed->SizePixels = core::Vec2{YGNodeLayoutGetWidth(Node), YGNodeLayoutGetHeight(Node)};
        core::Vec2 Position =
            Frame.ParentPositionPixels + core::Vec2{YGNodeLayoutGetLeft(Node), YGNodeLayoutGetTop(Node)};
        bool InView = true;
        if (const auto* Anchor = World.TryGet<UiWorldAnchorComponent>(Frame.Entity); Anchor != nullptr) {
            const std::optional<core::Vec2> Seen =
                ProjectAnchor(*Anchor, World.GetResource<UiWorldView>(), DisplayPixels);
            InView = Seen.has_value();
            if (Seen.has_value()) {
                Position = *Seen - (Placed->SizePixels * 0.5f);
            }
        }
        Placed->PositionPixels = Position;
        Placed->BorderPixels = core::Vec4{
            YGNodeLayoutGetBorder(Node, YGEdgeLeft),
            YGNodeLayoutGetBorder(Node, YGEdgeTop),
            YGNodeLayoutGetBorder(Node, YGEdgeRight),
            YGNodeLayoutGetBorder(Node, YGEdgeBottom),
        };
        Placed->PaddingPixels = core::Vec4{
            YGNodeLayoutGetPadding(Node, YGEdgeLeft),
            YGNodeLayoutGetPadding(Node, YGEdgeTop),
            YGNodeLayoutGetPadding(Node, YGEdgeRight),
            YGNodeLayoutGetPadding(Node, YGEdgeBottom),
        };
        Placed->BorderRadiusPixels = Style->BorderRadiusPixels * Factor;
        const bool Shown = Displayed && InView && IsOpened(World, Frame.Entity) &&
            IsShownBy(World.TryGet<world::VisibilityComponent>(Frame.Entity), Frame.ParentShown);
        Placed->Shown = Shown;
        Placed->ClipMinPixels = Frame.ClipMinPixels;
        Placed->ClipMaxPixels = Frame.ClipMaxPixels;
        const std::vector<world::EntityId>& Children = Tree.Children.at(Frame.Entity.Pack64());
        Placed->ContentSizePixels = MeasureContent(Tree, Layout, Frame.Entity, Node);
        if (const auto* Rows = World.TryGet<UiListRuntimeComponent>(Frame.Entity);
            Rows != nullptr && Rows->RowHeightPixels > 0.0f) {
            const f32 AllRows = static_cast<f32>(Rows->ItemCount) * Rows->RowHeightPixels * Factor;
            Placed->ContentSizePixels.y = Placed->PaddingPixels.y + AllRows + Placed->PaddingPixels.w;
        }
        Placed->ScrollOffsetPixels =
            ApplyScroll(*Style, *Placed, World.TryGet<ScrollPositionComponent>(Frame.Entity), Factor);
        PlaceFrame ChildFrame{
            .ParentPositionPixels = Position - Placed->ScrollOffsetPixels,
            .ClipMinPixels = Frame.ClipMinPixels,
            .ClipMaxPixels = Frame.ClipMaxPixels,
            .ParentShown = Shown,
            .ParentDisplayed = Displayed,
        };
        ClipChildren(*Style, *Placed, ChildFrame);
        for (const world::EntityId Child : std::views::reverse(Children)) {
            ChildFrame.Entity = Child;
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

    const LayoutTree Tree = CollectTree(World, Layout, Frame, Scale.Factor);
    Layout.Prune(Frame);
    LinkChildren(Layout, Tree);
    ApplyTextMeasures(World, Layout, World.GetResource<UiTextService>(), Frame, Scale.Factor);

    const core::Vec2 Origin{SafeArea.LeftPixels, SafeArea.TopPixels};
    const f32 AvailableWidth =
        std::max(0.0f, static_cast<f32>(Display.WidthPixels) - SafeArea.LeftPixels - SafeArea.RightPixels);
    const f32 AvailableHeight =
        std::max(0.0f, static_cast<f32>(Display.HeightPixels) - SafeArea.TopPixels - SafeArea.BottomPixels);
    for (const world::EntityId Root : Tree.Roots) {
        YGNodeCalculateLayout(Layout.Find(Root)->Node, AvailableWidth, AvailableHeight, YGDirectionLTR);
        PlaceTree(
            World,
            Layout,
            Tree,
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
