#pragma once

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

// Components of UI entities (the UiWorld's, never the game World's). Names follow Bevy UI: Node, ZIndex, Text,
// TextLayout; NodeRuntime and TextRuntime are Bevy's ComputedNode and TextLayoutInfo under the engine's rule for
// computed state (AGENTS.md rule `write-owner`). Unlike Bevy, colors, fonts and sizes come from named styles
// (UiStyle.h): Text.Style and Panel. Lengths are reference pixels (UiScale: 1920x1080 by default) unless a name says
// otherwise.

namespace plana::ui {

// Defined in engine/ui/src only: the ui module writes NodeRuntimeComponent and TextRuntimeComponent.
struct UiWriteKey;

// A length in a Node style (Bevy `Val`). In files and patches it is a string: "auto", "12px" (reference pixels) or
// "50%" (of the parent's size along the same axis).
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

// The four sides of a Node's margin or padding.
struct UiEdges {
    UiLength Left = UiLength::Px(0.0f);
    UiLength Right = UiLength::Px(0.0f);
    UiLength Top = UiLength::Px(0.0f);
    UiLength Bottom = UiLength::Px(0.0f);

    constexpr bool operator==(const UiEdges&) const noexcept = default;
};

// The four border widths of a Node, in reference pixels.
struct UiBorder {
    f32 LeftPixels = 0.0f;
    f32 RightPixels = 0.0f;
    f32 TopPixels = 0.0f;
    f32 BottomPixels = 0.0f;

    constexpr bool operator==(const UiBorder&) const noexcept = default;
};

enum class UiDisplay : u8 {
    Flex,
    // Takes no space and draws nothing, children included.
    None,
};

enum class UiPositionType : u8 {
    // Placed by its parent's flex layout, then moved by Left/Right/Top/Bottom.
    Relative,
    // Taken out of the flex flow and placed by Left/Right/Top/Bottom inside its parent.
    Absolute,
};

enum class UiFlexDirection : u8 {
    Row,
    Column,
    RowReverse,
    ColumnReverse,
};

// What a Node does with children that reach past its box, along one axis (Bevy `OverflowAxis`).
enum class UiOverflow : u8 {
    Visible,
    // Children draw only inside the Node's padding box.
    Clip,
    // Clipped, and moved by the Node's ScrollPosition.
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
    // The parent's AlignItems.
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

// A UI box laid out by flexbox (Bevy `Node`). Every UI entity has one; a child (world::ChildOfComponent) is laid out
// inside its parent, and a root inside the display's safe area (UiSafeArea).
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
    // Corner radii: top-left, top-right, bottom-right, bottom-left.
    core::Vec4 BorderRadiusPixels{0.0f};
    UiOverflow OverflowX = UiOverflow::Visible;
    UiOverflow OverflowY = UiOverflow::Visible;

    bool operator==(const NodeComponent&) const noexcept = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where layout put a Node, in display pixels (UiScale applied), origin top-left (Bevy `ComputedNode`). Runtime only:
// ui.layout and ui.stack write it.
struct NodeRuntimeComponent {
    using RuntimeOf = NodeComponent;
    using WriteKey = UiWriteKey;

    core::Vec2 PositionPixels{0.0f, 0.0f};
    core::Vec2 SizePixels{0.0f, 0.0f};
    // Border widths and padding: left, top, right, bottom.
    core::Vec4 BorderPixels{0.0f};
    core::Vec4 PaddingPixels{0.0f};
    // Corner radii: top-left, top-right, bottom-right, bottom-left.
    core::Vec4 BorderRadiusPixels{0.0f};
    // Drawn: Display Flex and Visibility shown along the whole parent chain.
    bool Shown = true;
    // The area this Node draws in: the display, cut by the padding box of every clipping ancestor (Overflow Clip or
    // Scroll). Min and Max corners; empty (Max not above Min) draws nothing.
    core::Vec2 ClipMinPixels{0.0f, 0.0f};
    core::Vec2 ClipMaxPixels{0.0f, 0.0f};
    // The extent of the children (from the padding box's top-left), and how far a Scroll Node moved them: its
    // ScrollPosition, kept between zero and how far the children reach past the box.
    core::Vec2 ContentSizePixels{0.0f, 0.0f};
    core::Vec2 ScrollOffsetPixels{0.0f, 0.0f};
    // Where the Node draws after the UiTransforms and UiOpacity of it and its parents (ui.stack): its center, its
    // scale and turn, and how opaque it is. Layout and clipping use the box above, untouched by them.
    core::Vec2 DrawCenterPixels{0.0f, 0.0f};
    core::Vec2 DrawScale{1.0f, 1.0f};
    core::Radians DrawRotation{};
    f32 DrawOpacity = 1.0f;
    // Draw order among every shown node (0 first, drawn under the rest).
    u32 StackIndex = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The look of a Node's box: a panel style (UiStyles::PanelStyles) gives its fill and border color. Border widths are
// Node.Border.
struct PanelComponent {
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// How far a Node with Overflow Scroll has scrolled its children (Bevy `ScrollPosition`), in reference pixels from the
// top-left. Layout keeps the applied offset inside the children's extent (NodeRuntime.ScrollOffsetPixels) and leaves
// this value as set.
struct ScrollPositionComponent {
    core::Vec2 OffsetPixels{0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// An image stretched over the Node's box (Bevy `ImageNode`): content, such as an item icon. The look of boxes (frames,
// 9-slice) comes from panel styles instead. Image is a cooked texture key ("game://ui/icons/sword" for
// ui/icons/sword.png, cmake/PlanaGameProject.cmake).
struct ImageNodeComponent {
    std::string Image;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Moves, scales and turns a Node and everything under it after layout (Bevy `UiTransform`), about the Node's center;
// layout, clipping and the other nodes do not move. A scale that differs per axis under a turned parent is drawn
// without the shear it would make.
struct UiTransformComponent {
    // Reference pixels, right and down.
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    // Clockwise.
    core::Degrees Rotation{};

    bool operator==(const UiTransformComponent&) const noexcept = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Places a Node over a point of the game world, drawn flat on the screen (an "E to open" prompt above a door): layout
// puts the Node's center where Position is seen from the camera (UiWorldView) each frame, and the Node and everything
// under it are hidden while the point is behind the camera, farther than MaxDistanceM (0: no limit), or when there is
// no camera. The game sends Position through a binding ("to": "UiWorldAnchor.position"), never by touching the Node.
// Give the Node "position_type": "Absolute", so it takes no room in its parent's layout.
struct UiWorldAnchorComponent {
    core::WorldPosition64 Position{};
    f32 MaxDistanceM = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// How opaque a Node and everything under it draw: 0 invisible, 1 as their styles say.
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

// Eases changes instead of showing them at once: a new UiTransform or UiOpacity value, and new colors from switching
// this Node's panel or text style, move from what shows to the new value over DurationSec of the UI clock (which runs
// while the game is paused).
struct UiTransitionComponent {
    f32 DurationSec = 0.2f;
    UiEasing Easing = UiEasing::EaseOut;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What a UiTransition eases.
struct UiTransitionValues {
    core::Vec2 TranslationPixels{0.0f, 0.0f};
    core::Vec2 Scale{1.0f, 1.0f};
    core::Degrees Rotation{};
    f32 Opacity = 1.0f;
    // Panel fill and border, text color; a style without one is the same color with alpha 0.
    core::Vec4 FillColor{0.0f};
    core::Vec4 BorderColor{0.0f};
    core::Vec4 TextColor{0.0f};

    bool operator==(const UiTransitionValues&) const noexcept = default;
};

// Where a UiTransition is: easing from From to To since StartSec (UI clock). Shown is what draws this frame. Runtime
// only: ui.transition writes it.
struct UiTransitionRuntimeComponent {
    using RuntimeOf = UiTransitionComponent;
    using WriteKey = UiWriteKey;

    UiTransitionValues From;
    UiTransitionValues To;
    UiTransitionValues Shown;
    f64 StartSec = 0.0;
    // False until the first frame, which shows To at once.
    bool Started = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Draw order among siblings (Bevy `ZIndex`): higher draws later, on top; equal values keep child order.
struct ZIndexComponent {
    i32 Value = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Draw order across a whole screen (Bevy `GlobalZIndex`): the Node and its children draw over every Node of its screen
// without one (and over lower values), and its parents' Overflow does not clip it. For what opens over the rest of a
// screen: a dropdown's list, later tooltips and context menus.
struct GlobalZIndexComponent {
    i32 Value = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What the pointer does to a Button (Bevy `Interaction`).
enum class UiInteraction : u8 {
    None,
    // The pointer is over it.
    Hovered,
    // The pointer went down on it and is still down.
    Pressed,
};

// A Node players press (Bevy `Button`): a pointer click (down and up on it), or confirm while it has the input focus
// (InputFocus). Pressing it asks for its UiAction. Style is a button style (UiStyles::ButtonStyles): each state's panel
// style on this Node's Panel and text style on its Text children, so the button owns those two style names. A
// disabled button takes the pointer but never the focus and asks for nothing.
struct ButtonComponent {
    core::StringId Style;
    bool Disabled = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where the pointer is on a Button. Runtime only: ui.focus writes it.
struct InteractionRuntimeComponent {
    using RuntimeOf = ButtonComponent;
    using WriteKey = UiWriteKey;

    UiInteraction Value = UiInteraction::None;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The game action a Button asks for when pressed: the game gets it as a gameplay::UiActionMessage on its next tick.
// The game registers the names it handles (GameComponentRegistrar::RegisterUiAction); a screen naming another does
// not load.
struct UiActionComponent {
    core::StringId Name;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Button that is on or off (Bevy `Checkbox`). A click or confirm flips Checked and asks for the Button's UiAction
// with the new value (1 checked, 0 not). Bind Checked to the game's value ("Checkbox.checked"): the game decides, and
// the box shows what it decided. The Button's style draws the whole Node (the row, with its label as a Text child);
// the checkbox style draws the box at the Node's left edge, inside its border, so give the Node left padding for it.
struct CheckboxComponent {
    bool Checked = false;
    // A checkbox style (UiStyles::CheckboxStyles): the box and the check mark.
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Button that holds a number from Min to Max (Bevy `Slider`). Pressing it sets the value under the pointer and
// dragging moves it; while it has the input focus, left and right step it. Each change asks for the Button's UiAction
// with the new value. Bind Value to the game's value ("Slider.value"): the game decides, and the slider shows what it
// decided. The slider style draws the track across the Node's content box, the fill up to the value and the thumb.
struct SliderComponent {
    f32 Min = 0.0f;
    f32 Max = 1.0f;
    // Values are Min plus whole steps; 0 allows any value, and left and right then move a tenth of the range.
    f32 Step = 0.0f;
    f32 Value = 0.0f;
    // A slider style (UiStyles::SliderStyles): track, fill and thumb.
    core::StringId Style;

    // Value on the range and its steps; Min when the range is empty.
    [[nodiscard]] f32 Clamp(f32 Asked) const noexcept;
    // Where Value sits on the range, 0 at Min to 1 at Max.
    [[nodiscard]] f32 Fraction() const noexcept;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Button that opens a list of choices over the rest of the screen and shows the chosen one (a combo box). Its options
// are the Buttons among the children of its DropdownPopup child, in child order (written out, or made by a UiList from
// a game array); option i is chosen by Selected i. A click or confirm opens the list with the focus on the chosen
// option; choosing one closes it and asks for the Dropdown's UiAction with the option's index as the value. Cancel or a
// press outside the list closes it and asks for nothing. While the list is open, only its options take input. Bind
// Selected to the game's value ("Dropdown.selected"): the game decides. The Dropdown's own Text children show the
// chosen option's text (its Text's key and args).
struct DropdownComponent {
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether a Dropdown's list is open. Runtime only: ui.focus writes it.
struct DropdownRuntimeComponent {
    using RuntimeOf = DropdownComponent;
    using WriteKey = UiWriteKey;

    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The list of a Dropdown, its parent: shown only while the Dropdown is open, over the rest of the screen
// (GlobalZIndex). Give it position_type Absolute (top: 100% opens it below the Dropdown) so it takes no room.
struct DropdownPopupComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The named values a Text's string takes ("{ammo} / {max}"), by name. In files and patches it is an object of
// strings, numbers or booleans: {"ammo": 12, "max": 30}. Numbers and names only: what players read comes from the
// string table (Text.Key).
struct UiTextArgs {
    // Sorted by name, one value per name; each a string, number or boolean.
    std::vector<std::pair<std::string, core::Json>> Values;

    // Sets Name to Value, keeping the order.
    void Set(std::string_view Name, core::Json Value);
    [[nodiscard]] const core::Json* Find(std::string_view Name) const noexcept;
    // Value as it is written into the text: a string as it is, a whole number without a fraction, true or false.
    [[nodiscard]] static std::string FormatValue(const core::Json& Value);

    bool operator==(const UiTextArgs&) const = default;
};

// Text shown in a Node (Bevy `Text`): the key of a string-table entry (UiStringTable) and the values of its {name}
// placeholders. There is no field for the text itself, so every string players read can be translated. The Node
// sizes itself to the text unless its style gives a size; a Text node lays out no children.
struct TextComponent {
    core::StringId Key;
    UiTextArgs Args{};
    // A text style (UiStyles::TextStyles): font, size and color.
    core::StringId Style;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class UiJustifyText : u8 {
    Left,
    Center,
    Right,
};

enum class UiLineBreak : u8 {
    // Between words, and between any two Hangul or CJK characters (as in Korean books).
    WordOrCharacter,
    // Between any two characters.
    AnyCharacter,
    // Only at line breaks in the string.
    NoWrap,
};

// How a Text's lines are broken and aligned in its Node (Bevy `TextLayout`).
struct TextLayoutComponent {
    UiJustifyText Justify = UiJustifyText::Left;
    UiLineBreak LineBreak = UiLineBreak::WordOrCharacter;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A Text laid out (Bevy `TextLayoutInfo`): the string after the string table and Args, and a quad per glyph. Runtime
// only: ui.text_resolve and ui.text_layout write it.
struct TextRuntimeComponent {
    using RuntimeOf = TextComponent;
    using WriteKey = UiWriteKey;

    // What the Text reads now; the key itself when the string table has no entry for it.
    std::string String;
    // The laid-out text's extent in display pixels.
    core::Vec2 SizePixels{0.0f, 0.0f};
    u32 LineCount = 0;
    // In display pixels from the top-left of the Node's content box (inside border and padding), with where each
    // glyph's signed distance field sits in the glyph atlas.
    std::vector<core::UiQuad> Glyphs;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where a bound value comes from (UiBind, UiList): a reflected field of a game resource, written
// "InteractionPrompt.text" (the resource's name, then the field's JSON key), or, inside a UiList template, the list
// item: "item" for the whole item, "item.name" for a member of an object item.
struct UiBindSource {
    core::StringId Resource;
    // A JSON key; empty for a whole list item.
    std::string Field;

    bool operator==(const UiBindSource&) const = default;
};

// The Resource of a source that names the list item.
inline constexpr core::StringId UiListItemSource = "item"_id;

// What a binding writes on its own entity.
enum class UiBindTarget : u8 {
    // One value of Text.Args ("Text.args.<name>"): a string, number or boolean.
    TextArg,
    // "Text.key" and "Text.style": a string.
    TextKey,
    TextStyle,
    // "Panel.style": a string.
    PanelStyle,
    // "ImageNode.image": a string.
    Image,
    // "Visibility.value": a boolean, true shows (Inherited) and false hides.
    Visibility,
    // "Checkbox.checked": a boolean.
    CheckboxChecked,
    // "Slider.value": a number.
    SliderValue,
    // "Dropdown.selected": a whole number, 0 or more.
    DropdownSelected,
    // "UiWorldAnchor.position": a world position (or a float vector) in meters.
    WorldAnchor,
};

// One copy from the game to the UI, written {"to": "Text.args.ammo", "from": "PlayerAmmo.current"}.
struct UiBinding {
    UiBindTarget To = UiBindTarget::TextArg;
    // The argument name of a TextArg target.
    std::string ArgName;
    UiBindSource From;

    bool operator==(const UiBinding&) const = default;
};

// Copies game values into this entity's UI fields every frame (ui.bind), so game code never touches UI entities.
// Loading a screen checks that every source exists and fits its target.
struct UiBindComponent {
    std::vector<UiBinding> Bindings;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A list as long as a game array: one copy of Template (a .ui.json file with one root entity) for each item of From,
// made as this Node's children in item order. Bindings inside the template read the item ("item", "item.name"). A
// template file may hold a "preview_item" (one item, as the game's array holds it) that the template shows when it is
// loaded as a screen of its own, so a designer previews it (plana.exe --ui-screen); lists never read it.
struct UiListComponent {
    UiBindSource From;
    std::string Template;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The items a UiList made, in item order. Runtime only: the UI world's list step writes it.
struct UiListRuntimeComponent {
    using RuntimeOf = UiListComponent;
    using WriteKey = UiWriteKey;

    std::vector<world::EntityRef> Items;
    u32 ItemCount = 0;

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

// "Resource.field", or "item" / "item.field".
template <>
struct FieldCodec<ui::UiBindSource> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const ui::UiBindSource& Value);
    [[nodiscard]] static Result<ui::UiBindSource> FromJson(const Json& Value);
};

// {"to": "Text.args.ammo", "from": "PlayerAmmo.current"}.
template <>
struct FieldCodec<ui::UiBinding> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ui::UiBinding& Value);
    [[nodiscard]] static Result<ui::UiBinding> FromJson(const Json& Value);
};

template <>
struct FieldCodec<ui::UiTextArgs> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ui::UiTextArgs& Value);
    [[nodiscard]] static Result<ui::UiTextArgs> FromJson(const Json& Value);
};

}  // namespace plana::core
