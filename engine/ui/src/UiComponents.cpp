#include "plana/ui/UiComponents.h"

#include <charconv>
#include <cmath>
#include <format>
#include <string_view>

namespace plana::core {

Json FieldCodec<ui::UiLength>::ToJson(const ui::UiLength& Value) {
    switch (Value.Kind) {
        case ui::UiLength::Unit::Auto:
            return std::string("auto");
        case ui::UiLength::Unit::Px:
            return std::format("{}px", Value.Value);
        case ui::UiLength::Unit::Percent:
            return std::format("{}%", Value.Value);
    }
    return std::string("auto");
}

bool FieldCodec<ui::UiLength>::FromJson(const Json& Value, ui::UiLength& OutValue, std::string& OutError) {
    constexpr std::string_view Expected = R"(expected "auto", a length in pixels ("12px") or a percentage ("50%"))";
    const std::string* Text = Value.AsString();
    if (Text == nullptr) {
        OutError = std::string(Expected);
        return false;
    }
    if (*Text == "auto") {
        OutValue = ui::UiLength::Auto();
        return true;
    }
    std::string_view Number = *Text;
    ui::UiLength::Unit ParsedUnit = ui::UiLength::Unit::Auto;
    if (Number.ends_with("px")) {
        ParsedUnit = ui::UiLength::Unit::Px;
        Number.remove_suffix(2);
    } else if (Number.ends_with('%')) {
        ParsedUnit = ui::UiLength::Unit::Percent;
        Number.remove_suffix(1);
    } else {
        OutError = std::format("{}, got \"{}\"", Expected, *Text);
        return false;
    }
    f32 Parsed = 0.0f;
    const auto [End, Error] = std::from_chars(Number.data(), Number.data() + Number.size(), Parsed);
    if (Number.empty() || Error != std::errc{} || End != Number.data() + Number.size() || !std::isfinite(Parsed)) {
        OutError = std::format("{}, got \"{}\"", Expected, *Text);
        return false;
    }
    OutValue = ui::UiLength{.Kind = ParsedUnit, .Value = Parsed};
    return true;
}

}  // namespace plana::core

namespace plana::ui {

const core::TypeDescriptor& NodeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<NodeComponent>("Node", "A UI box laid out by flexbox inside its parent or the safe area")
            .EnumField("Display", &NodeComponent::Display, core::FieldFlags::Default, "None removes it and children")
            .EnumField("PositionType", &NodeComponent::PositionType, core::FieldFlags::Default, "Relative or Absolute")
            .Field("Left", &NodeComponent::Left, core::FieldFlags::Default, "Offset from the left edge")
            .Field("Right", &NodeComponent::Right, core::FieldFlags::Default, "Offset from the right edge")
            .Field("Top", &NodeComponent::Top, core::FieldFlags::Default, "Offset from the top edge")
            .Field("Bottom", &NodeComponent::Bottom, core::FieldFlags::Default, "Offset from the bottom edge")
            .Field("Width", &NodeComponent::Width)
            .Field("Height", &NodeComponent::Height)
            .Field("MinWidth", &NodeComponent::MinWidth)
            .Field("MinHeight", &NodeComponent::MinHeight)
            .Field("MaxWidth", &NodeComponent::MaxWidth)
            .Field("MaxHeight", &NodeComponent::MaxHeight)
            .EnumField("FlexDirection", &NodeComponent::FlexDirection)
            .EnumField("FlexWrap", &NodeComponent::FlexWrap)
            .Field(
                "FlexGrowFactor",
                &NodeComponent::FlexGrowFactor,
                core::FieldFlags::Default,
                "Share of the parent's spare main-axis space"
            )
            .AtLeast(0.0)
            .Field(
                "FlexShrinkFactor",
                &NodeComponent::FlexShrinkFactor,
                core::FieldFlags::Default,
                "Share of the parent's main-axis overflow it gives up"
            )
            .AtLeast(0.0)
            .Field("FlexBasis", &NodeComponent::FlexBasis)
            .EnumField("AlignItems", &NodeComponent::AlignItems)
            .EnumField("AlignSelf", &NodeComponent::AlignSelf)
            .EnumField("AlignContent", &NodeComponent::AlignContent)
            .EnumField("JustifyContent", &NodeComponent::JustifyContent)
            .Field("Margin.Left", &NodeComponent::Margin, &UiEdges::Left)
            .Field("Margin.Right", &NodeComponent::Margin, &UiEdges::Right)
            .Field("Margin.Top", &NodeComponent::Margin, &UiEdges::Top)
            .Field("Margin.Bottom", &NodeComponent::Margin, &UiEdges::Bottom)
            .Field("Padding.Left", &NodeComponent::Padding, &UiEdges::Left)
            .Field("Padding.Right", &NodeComponent::Padding, &UiEdges::Right)
            .Field("Padding.Top", &NodeComponent::Padding, &UiEdges::Top)
            .Field("Padding.Bottom", &NodeComponent::Padding, &UiEdges::Bottom)
            .Field("Border.LeftPixels", &NodeComponent::Border, &UiBorder::LeftPixels)
            .AtLeast(0.0)
            .Field("Border.RightPixels", &NodeComponent::Border, &UiBorder::RightPixels)
            .AtLeast(0.0)
            .Field("Border.TopPixels", &NodeComponent::Border, &UiBorder::TopPixels)
            .AtLeast(0.0)
            .Field("Border.BottomPixels", &NodeComponent::Border, &UiBorder::BottomPixels)
            .AtLeast(0.0)
            .Field("RowGap", &NodeComponent::RowGap)
            .Field("ColumnGap", &NodeComponent::ColumnGap)
            .Field(
                "BorderRadiusPixels",
                &NodeComponent::BorderRadiusPixels,
                core::FieldFlags::Default,
                "Corner radii: top-left, top-right, bottom-right, bottom-left"
            )
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& NodeRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Shown = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<NodeRuntimeComponent>("NodeRuntime", "Where layout put a Node, in display pixels")
            .MarkRuntimeOnly()
            .Field("PositionPixels", &NodeRuntimeComponent::PositionPixels, Shown, "Top-left corner")
            .Field("SizePixels", &NodeRuntimeComponent::SizePixels, Shown)
            .Field("BorderPixels", &NodeRuntimeComponent::BorderPixels, Shown, "Left, top, right, bottom")
            .Field("PaddingPixels", &NodeRuntimeComponent::PaddingPixels, Shown, "Left, top, right, bottom")
            .Field(
                "BorderRadiusPixels",
                &NodeRuntimeComponent::BorderRadiusPixels,
                Shown,
                "Top-left, top-right, bottom-right, bottom-left"
            )
            .Field("Shown", &NodeRuntimeComponent::Shown, Shown, "Drawn: displayed and visible up the parent chain")
            .Field("StackIndex", &NodeRuntimeComponent::StackIndex, Shown, "Draw order, 0 first")
            .Build();
    return Description;
}

const core::TypeDescriptor& BackgroundColorComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<BackgroundColorComponent>("BackgroundColor", "Fill of a Node inside its border")
            .Requires<NodeComponent>()
            .Field("Color", &BackgroundColorComponent::Color, core::FieldFlags::Default, "Display RGBA, 0..1")
            .Range(0.0, 1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& BorderColorComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<BorderColorComponent>("BorderColor", "Color of a Node's border (widths: Node.Border)")
            .Requires<NodeComponent>()
            .Field("Color", &BorderColorComponent::Color, core::FieldFlags::Default, "Display RGBA, 0..1")
            .Range(0.0, 1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& ZIndexComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ZIndexComponent>("ZIndex", "Draw order among siblings: higher draws on top")
            .Requires<NodeComponent>()
            .Field("Value", &ZIndexComponent::Value)
            .Build();
    return Description;
}

}  // namespace plana::ui
