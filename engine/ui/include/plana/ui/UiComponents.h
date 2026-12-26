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

struct NodeArea {
    core::Vec2 MinPixels{0.0f, 0.0f};
    core::Vec2 SizePixels{0.0f, 0.0f};

    [[nodiscard]] core::Vec2 MaxPixels() const noexcept {
        return MinPixels + SizePixels;
    }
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

    // Where children show: the node without its border.
    [[nodiscard]] NodeArea InsideBorder() const noexcept;
    // Where the node's own content goes: without its border and padding.
    [[nodiscard]] NodeArea InsidePadding() const noexcept;
    // How far the content can scroll.
    [[nodiscard]] core::Vec2 ScrollReachPixels() const noexcept;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PanelComponent {
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ScrollPositionComponent {
    core::Vec2 OffsetPixels{0.0f, 0.0f};
    core::StringId Bar;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ImageNodeComponent {
    std::string Image;
    core::StringId Color;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Shows the image of an input action's key for the device the player used last (world::InputPrompts) in the entity's
// ImageNode; empty when the action has no key with an image on that device.
struct InputPromptComponent {
    core::StringId Action;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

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

struct UiRadialFillComponent {
    f32 Fraction = 1.0f;
    core::Degrees Start{};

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
    core::Vec4 FillEndColor{0.0f};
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

struct UiClipComponent {
    std::vector<UiClipKey> Keys;
    bool Loop = false;
    bool Autoplay = true;
    u32 PlayCount = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiClipRuntimeComponent {
    using RuntimeOf = UiClipComponent;
    using WriteKey = UiWriteKey;

    f64 StartSec = 0.0;
    bool Started = false;
    bool Played = false;
    u32 PlayCount = 0;
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Degrees Rotation{};
    f32 Opacity = 1.0f;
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
    // How long the pointer has rested on it, also on a disabled one; 0 while it is held.
    f32 PointedSec = 0.0f;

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
    // A drag goes on past both ends, so its numbers may lie outside Min and Max.
    bool Endless = false;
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

struct PopupComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MenuComponent {
    // Opens at the pointer on a right click on a list row beside or below it, instead of by a click on itself.
    bool AtPointer = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MenuRuntimeComponent {
    using RuntimeOf = MenuComponent;
    using WriteKey = UiWriteKey;

    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TooltipComponent {
    f32 DelaySec = 0.4f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TabsComponent {
    core::StringId Selected;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TabPageComponent {
    core::StringId Name;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TabButtonComponent {
    core::StringId Page;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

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
    f32 LargestPixels = 0.0f;
    f32 Direction = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TextureNodeComponent {
    core::StringId Texture;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DrawingNodeComponent {
    core::StringId Drawing;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DragSourceComponent {
    std::string Payload;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DropTargetComponent {
    core::StringId Action;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TextInputComponent {
    std::string Text;
    u32 MaxCharacters = 256;
    core::StringId Style;
    bool ClearOnCancel = false;
    // The first click selects all of the text, so typing replaces it.
    bool SelectOnClick = false;
    // Submitting empties the field and typing goes on, as in a chat.
    bool ClearOnSubmit = false;
    // Lines wrap and Shift+Enter starts a new one.
    bool MultiLine = false;
    // Its text can be selected and copied only.
    bool ReadOnly = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TextInputState {
    std::string Text;
    u32 CaretByte = 0;
    u32 AnchorByte = 0;
};

struct TextInputRuntimeComponent {
    using RuntimeOf = TextInputComponent;
    using WriteKey = UiWriteKey;

    bool Editing = false;
    u32 CaretByte = 0;
    u32 AnchorByte = 0;
    std::string Composition;
    // The person changed the text since editing began.
    bool Typed = false;
    // Editing began with a click, not with the menu's focus.
    bool ByPointer = false;
    f64 CaretMovedSec = 0.0;
    f64 PressedSec = -1.0;
    // The pointer that placed the caret, until it moves: what a click selected stays selected.
    core::Vec2 PressedPixels{-1.0f, -1.0f};
    // What the field held before each edit since editing began, and what an undo took back.
    std::vector<TextInputState> UndoStates;
    std::vector<TextInputState> RedoStates;
    // Letters typed one after another undo together.
    bool InTypingRun = false;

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
    f32 VisibleRatio = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiCaretStop {
    u32 Byte = 0;
    f32 XPixels = 0.0f;
    u32 Line = 0;

    bool operator==(const UiCaretStop&) const noexcept = default;
};

struct TextRuntimeComponent {
    using RuntimeOf = TextComponent;
    using WriteKey = UiWriteKey;

    // The Text's own style, or the look of the Button around it.
    core::StringId Style;
    std::string String;
    core::Vec2 SizePixels{0.0f, 0.0f};
    u32 LineCount = 0;
    f32 LineHeightPixels = 0.0f;
    std::vector<core::UiQuad> Glyphs;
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
    ButtonStyle,
    Image,
    Visibility,
    CheckboxChecked,
    SliderValue,
    SliderEndless,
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
    Drawing,
    TransformTranslation,
    TransformScale,
    TransformRotation,
    Opacity,
    ClipPlayCount,
    TextVisibleRatio,
    RadialFraction,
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

// An item with a "key" field keeps its row, and what is typed or dragged in it, when items are added or removed before
// it. Only a virtual list places its rows itself, so only there keys may move.
struct UiListComponent {
    UiBindSource From;
    std::string Template;
    std::vector<std::string> ItemTemplates;
    bool Virtual = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiTreeComponent {
    f32 IndentPixels = 24.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiTreeRuntimeComponent {
    using RuntimeOf = UiTreeComponent;
    using WriteKey = UiWriteKey;

    std::vector<u32> Expanded;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TreeToggleComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiListRuntimeComponent {
    using RuntimeOf = UiListComponent;
    using WriteKey = UiWriteKey;

    std::vector<world::EntityRef> Items;
    std::vector<u32> ItemIndexes;
    std::vector<u32> TemplateIndexes;
    // Each row's item key, or its index in the array.
    std::vector<std::string> Keys;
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
