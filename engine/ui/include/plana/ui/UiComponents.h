#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"
#include "plana/world/EntityRef.h"

namespace plana::ui {

struct UiWriteKey;

struct UiLength {
    enum class Unit : u8 {
        Auto,
        Px,
        Percent,
    };

    Unit Kind = Unit::Auto;
    f32 Value = 0.0f;

    [[nodiscard]] static constexpr UiLength Auto() noexcept {
        return UiLength{};
    }
    [[nodiscard]] static constexpr UiLength Px(f32 Pixels) noexcept {
        return UiLength{.Kind = Unit::Px, .Value = Pixels};
    }
    [[nodiscard]] static constexpr UiLength Percent(f32 Percentage) noexcept {
        return UiLength{.Kind = Unit::Percent, .Value = Percentage};
    }

    constexpr bool operator==(const UiLength&) const noexcept = default;
};

struct UiEdges {
    UiLength Left = UiLength::Px(0.0f);
    UiLength Right = UiLength::Px(0.0f);
    UiLength Top = UiLength::Px(0.0f);
    UiLength Bottom = UiLength::Px(0.0f);

    constexpr bool operator==(const UiEdges&) const noexcept = default;
};

struct UiBorder {
    f32 LeftPixels = 0.0f;
    f32 RightPixels = 0.0f;
    f32 TopPixels = 0.0f;
    f32 BottomPixels = 0.0f;

    constexpr bool operator==(const UiBorder&) const noexcept = default;
};

enum class UiDisplay : u8 {
    Flex,
    None,
};

enum class UiPositionType : u8 {
    Relative,
    Absolute,
};

enum class UiFlexDirection : u8 {
    Row,
    Column,
    RowReverse,
    ColumnReverse,
};

enum class UiOverflow : u8 {
    Visible,
    Clip,
    Scroll,
};

enum class UiFlexWrap : u8 {
    NoWrap,
    Wrap,
    WrapReverse,
};

enum class UiAlignItems : u8 {
    Stretch,
    FlexStart,
    FlexEnd,
    Center,
    Baseline,
};

enum class UiAlignSelf : u8 {
    Auto,
    Stretch,
    FlexStart,
    FlexEnd,
    Center,
    Baseline,
};

enum class UiAlignContent : u8 {
    FlexStart,
    FlexEnd,
    Center,
    Stretch,
    SpaceBetween,
    SpaceAround,
    SpaceEvenly,
};

enum class UiJustifyContent : u8 {
    FlexStart,
    FlexEnd,
    Center,
    SpaceBetween,
    SpaceAround,
    SpaceEvenly,
};

struct NodeComponent {
    UiDisplay Display = UiDisplay::Flex;
    UiPositionType PositionType = UiPositionType::Relative;
    UiLength Left{};
    UiLength Right{};
    UiLength Top{};
    UiLength Bottom{};
    UiLength Width{};
    UiLength Height{};
    UiLength MinWidth{};
    UiLength MinHeight{};
    UiLength MaxWidth{};
    UiLength MaxHeight{};
    UiFlexDirection FlexDirection = UiFlexDirection::Row;
    UiFlexWrap FlexWrap = UiFlexWrap::NoWrap;
    f32 FlexGrowFactor = 0.0f;
    f32 FlexShrinkFactor = 1.0f;
    UiLength FlexBasis{};
    UiAlignItems AlignItems = UiAlignItems::Stretch;
    UiAlignSelf AlignSelf = UiAlignSelf::Auto;
    UiAlignContent AlignContent = UiAlignContent::FlexStart;
    UiJustifyContent JustifyContent = UiJustifyContent::FlexStart;
    UiEdges Margin{};
    UiEdges Padding{};
    UiBorder Border{};
    UiLength RowGap = UiLength::Px(0.0f);
    UiLength ColumnGap = UiLength::Px(0.0f);
    core::Vec4 BorderRadiusPixels{0.0f};
    UiOverflow OverflowX = UiOverflow::Visible;
    UiOverflow OverflowY = UiOverflow::Visible;

    bool operator==(const NodeComponent&) const noexcept = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NodeRuntimeComponent {
    using RuntimeOf = NodeComponent;
    using WriteKey = UiWriteKey;

    core::Vec2 PositionPixels{0.0f, 0.0f};
    core::Vec2 SizePixels{0.0f, 0.0f};
    core::Vec4 BorderPixels{0.0f};
    core::Vec4 PaddingPixels{0.0f};
    core::Vec4 BorderRadiusPixels{0.0f};
    bool Shown = true;
    core::Vec2 ClipMinPixels{0.0f, 0.0f};
    core::Vec2 ClipMaxPixels{0.0f, 0.0f};
    core::Vec2 ContentSizePixels{0.0f, 0.0f};
    core::Vec2 ScrollOffsetPixels{0.0f, 0.0f};
    core::Vec2 DrawCenterPixels{0.0f, 0.0f};
    core::Vec2 DrawScale{1.0f, 1.0f};
    core::Radians DrawRotation{};
    f32 DrawOpacity = 1.0f;
    u32 StackIndex = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PanelComponent {
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScrollPositionComponent {
    core::Vec2 OffsetPixels{0.0f, 0.0f};
    // A scroll_bar_styles name: the Node draws that bar while its content is taller than its box. Empty = no bar.
    core::StringId Bar;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ImageNodeComponent {
    std::string Image;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A video shown over the Node's box while the Node is drawn: it starts when the Node first draws, stops when it no
// longer does (its screen closed, the Node hidden), and its sound plays with it. A video that does not loop holds its
// last picture at the end and asks the game for FinishedAction, if one is named.
struct VideoNodeComponent {
    std::string Video;
    bool Loop = false;
    core::StringId FinishedAction;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiTransformComponent {
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Degrees Rotation{};

    bool operator==(const UiTransformComponent&) const noexcept = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiWorldAnchorComponent {
    core::WorldPosition64 Position{};
    f32 MaxDistanceM = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiOpacityComponent {
    f32 Value = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class UiEasing : u8 {
    Linear,
    EaseIn,
    EaseOut,
    EaseInOut,
};

struct UiTransitionComponent {
    f32 DurationSec = 0.2f;
    UiEasing Easing = UiEasing::EaseOut;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiTransitionValues {
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Degrees Rotation{};
    f32 Opacity = 1.0f;
    core::Vec4 FillColor{0.0f};
    core::Vec4 BorderColor{0.0f};
    core::Vec4 TextColor{0.0f};

    bool operator==(const UiTransitionValues&) const noexcept = default;
};

struct UiTransitionRuntimeComponent {
    using RuntimeOf = UiTransitionComponent;
    using WriteKey = UiWriteKey;

    UiTransitionValues From;
    UiTransitionValues To;
    UiTransitionValues Shown;
    f64 StartSec = 0.0;
    bool Started = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One pose of a UiClip at TimeSec: what it adds to the Node's UiTransform, how much it multiplies its UiOpacity and,
// for each color it names, the color the Node draws in place of its style's. A key that leaves a color out keeps the
// one of the nearest key that names it. Easing shapes the way from the key before this one.
struct UiClipKey {
    f32 TimeSec = 0.0f;
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Degrees Rotation{};
    f32 Opacity = 1.0f;
    std::optional<core::Vec4> FillColor;
    std::optional<core::Vec4> BorderColor;
    std::optional<core::Vec4> TextColor;
    UiEasing Easing = UiEasing::Linear;
};

// Keyframes played on the UI clock from when the Node first updates, on top of its UiTransform and UiOpacity (moves
// add, scales and opacity multiply). Without Loop the clip holds its last key; with Loop it starts over after it.
struct UiClipComponent {
    std::vector<UiClipKey> Keys;
    bool Loop = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiClipRuntimeComponent {
    using RuntimeOf = UiClipComponent;
    using WriteKey = UiWriteKey;

    f64 StartSec = 0.0;
    bool Started = false;
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Degrees Rotation{};
    f32 Opacity = 1.0f;
    // Set only for the colors a key of the clip names; the others draw from the style.
    std::optional<core::Vec4> FillColor;
    std::optional<core::Vec4> BorderColor;
    std::optional<core::Vec4> TextColor;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ZIndexComponent {
    i32 Value = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GlobalZIndexComponent {
    i32 Value = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class UiInteraction : u8 {
    None,
    Hovered,
    Pressed,
};

struct ButtonComponent {
    core::StringId Style;
    bool Disabled = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct InteractionRuntimeComponent {
    using RuntimeOf = ButtonComponent;
    using WriteKey = UiWriteKey;

    UiInteraction Value = UiInteraction::None;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiActionComponent {
    core::StringId Name;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CheckboxComponent {
    bool Checked = false;
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SliderComponent {
    f32 Min = 0.0f;
    f32 Max = 1.0f;
    f32 Step = 0.0f;
    f32 Value = 0.0f;
    core::StringId Style;

    [[nodiscard]] f32 Clamp(f32 Asked) const noexcept;
    [[nodiscard]] f32 Fraction() const noexcept;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DropdownComponent {
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DropdownRuntimeComponent {
    using RuntimeOf = DropdownComponent;
    using WriteKey = UiWriteKey;

    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The list a Dropdown or Menu opens: its one child, drawn over the screen (GlobalZIndex) only while its parent is open.
struct PopupComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Button that opens its Popup child, a list of Buttons that each ask for their own UiAction (a menu bar's Scene menu,
// a right-click menu). Choosing an item closes every open menu. While a menu is open, pointing at a Menu beside it
// opens that one instead (a menu bar), and a Menu inside an open Popup is a submenu that opens when pointed at.
struct MenuComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MenuRuntimeComponent {
    using RuntimeOf = MenuComponent;
    using WriteKey = UiWriteKey;

    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Shown, over the screen (GlobalZIndex), only while the pointer is on its parent Button.
struct TooltipComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Node that shows one of its TabPage children, the one named Selected; the others take no room. A TabButton inside
// it, outside its pages, selects its Page and asks for the Tabs' UiAction with the page name as text.
struct TabsComponent {
    core::StringId Selected;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TabPageComponent {
    core::StringId Name;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Button that selects a page of the Tabs it is in; the selected page's button shows its pressed look.
struct TabButtonComponent {
    core::StringId Page;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Button a person drags to resize Target, a sibling Node: along its parent's flex direction, Target's width (row) or
// height (column) follows the pointer, in reference pixels, and stays at least MinPixels.
struct SplitterComponent {
    world::EntityRef Target{};
    f32 MinPixels = 64.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SplitterRuntimeComponent {
    using RuntimeOf = SplitterComponent;
    using WriteKey = UiWriteKey;

    bool Dragging = false;
    f32 StartPointerPixels = 0.0f;
    f32 StartSizePixels = 0.0f;
    // +1 when Target sits before the splitter (dragging toward the end grows it), -1 when after.
    f32 Direction = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Node filled with a texture the program that owns the UiWorld sets by name each frame (UiWorld::SetTexture), such
// as a 3D view rendered to a texture; it draws nothing while no texture has that name.
struct TextureNodeComponent {
    core::StringId Texture;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Button a person can drag onto a DropTarget, carrying Payload (a content path, an entity UUID). A press that moves a
// few pixels starts the drag instead of a click.
struct DragSourceComponent {
    std::string Payload;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Node that takes drops: releasing a DragSource over it asks for Action with the source's Payload as text.
struct DropTargetComponent {
    core::StringId Action;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A one-line field a person types into: a Button whose one Text child shows Text (its Text key is the placeholder
// shown while Text is empty). Clicking it or confirming it while focused starts editing; Enter or Escape, or focus
// moving away, ends it. Every change asks for the field's UiAction with the new text and Input 0; Enter asks once more
// with Input 1 (submitted), focus moving away with Input 2 (left), Escape does not. The field scrolls sideways to keep
// the caret in view (overflow_x Scroll).
struct TextInputComponent {
    std::string Text;
    u32 MaxCharacters = 256;
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TextInputRuntimeComponent {
    using RuntimeOf = TextInputComponent;
    using WriteKey = UiWriteKey;

    bool Editing = false;
    // Byte offsets into Text: the caret and the other end of the selection (equal when nothing is selected).
    u32 CaretByte = 0;
    u32 AnchorByte = 0;
    // The IME's unfinished text (a Hangul syllable being built), shown at the caret and not yet in Text.
    std::string Composition;
    f64 CaretMovedSec = 0.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiTextArgs {
    std::vector<std::pair<std::string, core::Json>> Values;

    void Set(std::string_view Name, core::Json Value);
    [[nodiscard]] const core::Json* Find(std::string_view Name) const noexcept;
    [[nodiscard]] static std::string FormatValue(const core::Json& Value);

    bool operator==(const UiTextArgs&) const = default;
};

struct TextComponent {
    core::StringId Key;
    UiTextArgs Args{};
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class UiJustifyText : u8 {
    Left,
    Center,
    Right,
};

enum class UiLineBreak : u8 {
    WordOrCharacter,
    AnyCharacter,
    NoWrap,
};

struct TextLayoutComponent {
    UiJustifyText Justify = UiJustifyText::Left;
    UiLineBreak LineBreak = UiLineBreak::WordOrCharacter;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where a caret before the character at Byte would stand, from the text's top-left corner.
struct UiCaretStop {
    u32 Byte = 0;
    f32 XPixels = 0.0f;
    u32 Line = 0;

    bool operator==(const UiCaretStop&) const noexcept = default;
};

struct TextRuntimeComponent {
    using RuntimeOf = TextComponent;
    using WriteKey = UiWriteKey;

    std::string String;
    core::Vec2 SizePixels{0.0f, 0.0f};
    u32 LineCount = 0;
    f32 LineHeightPixels = 0.0f;
    std::vector<core::UiQuad> Glyphs;
    // One stop per character cluster of String, then one after its end.
    std::vector<UiCaretStop> CaretStops;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiBindSource {
    core::StringId Resource;
    std::string Field;

    bool operator==(const UiBindSource&) const = default;
};

inline constexpr core::StringId UiListItemSource = "item"_id;

enum class UiBindTarget : u8 {
    TextArg,
    TextKey,
    TextStyle,
    PanelStyle,
    Image,
    Visibility,
    CheckboxChecked,
    SliderValue,
    DropdownSelected,
    TextInputText,
    WorldAnchor,
    NodeLeft,
    NodeTop,
    NodeWidth,
    NodeHeight,
    NodeDisplay,
    ButtonDisabled,
    DragPayload,
    Texture,
};

struct UiBinding {
    UiBindTarget To = UiBindTarget::TextArg;
    std::string ArgName;
    UiBindSource From;

    bool operator==(const UiBinding&) const = default;
};

struct UiBindComponent {
    std::vector<UiBinding> Bindings;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiListComponent {
    UiBindSource From;
    std::string Template;
    std::vector<std::string> ItemTemplates;
    bool Virtual = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A virtual UiList whose items are a tree in depth-first order: each item object has a whole-number "depth" (0 for a
// root, one more than its parent's). A row is shown while every ancestor of its item is expanded, and sits
// depth x IndentPixels from the list's left edge.
struct UiTreeComponent {
    f32 IndentPixels = 24.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiTreeRuntimeComponent {
    using RuntimeOf = UiTreeComponent;
    using WriteKey = UiWriteKey;

    // Array indexes of the expanded items; every item starts collapsed.
    std::vector<u32> Expanded;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Checkbox in a tree row's template that expands (checked) or collapses its item; hidden on items without
// children.
struct TreeToggleComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiListRuntimeComponent {
    using RuntimeOf = UiListComponent;
    using WriteKey = UiWriteKey;

    std::vector<world::EntityRef> Items;
    std::vector<u32> ItemIndexes;
    std::vector<u32> TemplateIndexes;
    u32 ItemCount = 0;
    f32 RowHeightPixels = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::ui

namespace plana::core {

template <>
struct FieldCodec<ui::UiLength> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const ui::UiLength& Value);
    [[nodiscard]] static Result<ui::UiLength> FromJson(const Json& Value);
};

template <>
struct FieldCodec<ui::UiBindSource> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const ui::UiBindSource& Value);
    [[nodiscard]] static Result<ui::UiBindSource> FromJson(const Json& Value);
};

template <>
struct FieldCodec<ui::UiBinding> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ui::UiBinding& Value);
    [[nodiscard]] static Result<ui::UiBinding> FromJson(const Json& Value);
};

// A UiClip key in .ui.json: {"time_sec": 1, "translation_pixels": [100, 0], "fill_color": [1, 0, 0, 1], "easing":
// "EaseIn"}; a field left out keeps the key's default (no move, scale 1, rotation 0, opacity 1, no color, Linear).
template <>
struct FieldCodec<ui::UiClipKey> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ui::UiClipKey& Value);
    [[nodiscard]] static Result<ui::UiClipKey> FromJson(const Json& Value);
};

template <>
struct FieldCodec<ui::UiTextArgs> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ui::UiTextArgs& Value);
    [[nodiscard]] static Result<ui::UiTextArgs> FromJson(const Json& Value);
};

}  // namespace plana::core
