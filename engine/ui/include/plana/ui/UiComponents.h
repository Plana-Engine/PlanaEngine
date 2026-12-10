#pragma once

#include <string>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

// Components of UI entities (the UiWorld's, never the game World's). Names follow Bevy UI: Node, BackgroundColor,
// BorderColor, ZIndex; NodeRuntime is Bevy's ComputedNode under the engine's rule for computed state (AGENTS.md rule
// `write-owner`). Lengths are reference pixels (UiScale: 1920x1080 by default) unless a name says otherwise.

namespace plana::ui {

// Defined in engine/ui/src only: the ui module writes NodeRuntimeComponent.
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
    // Draw order among every shown node (0 first, drawn under the rest).
    u32 StackIndex = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Fill of a Node's box inside its border (Bevy `BackgroundColor`): sRGB and alpha, 0..1, as in CSS.
struct BackgroundColorComponent {
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Color of a Node's border (Bevy `BorderColor`): sRGB and alpha, 0..1. Widths are Node.Border.
struct BorderColorComponent {
    core::Vec4 Color{0.0f, 0.0f, 0.0f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Draw order among siblings (Bevy `ZIndex`): higher draws later, on top; equal values keep child order.
struct ZIndexComponent {
    i32 Value = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::ui

namespace plana::core {

template <>
struct FieldCodec<ui::UiLength> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const ui::UiLength& Value);
    [[nodiscard]] static bool FromJson(const Json& Value, ui::UiLength& OutValue, std::string& OutError);
};

}  // namespace plana::core
