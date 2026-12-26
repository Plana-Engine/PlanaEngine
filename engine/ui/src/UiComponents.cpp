#include "plana/ui/UiComponents.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/JsonObjectReader.h"
#include "plana/world/Components.h"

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

Result<ui::UiLength> FieldCodec<ui::UiLength>::FromJson(const Json& Value) {
    constexpr std::string_view Expected = R"(expected "auto", a length in pixels ("12px") or a percentage ("50%"))";
    const std::string* Text = Value.AsString();
    if (Text == nullptr) {
        return Fail(ErrorCode::InvalidData, std::string(Expected));
    }
    if (*Text == "auto") {
        return ui::UiLength::Auto();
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
        return Fail(ErrorCode::InvalidData, std::format("{}, got \"{}\"", Expected, *Text));
    }
    f32 Parsed = 0.0f;
    const auto [End, Error] = std::from_chars(Number.data(), Number.data() + Number.size(), Parsed);
    if (Number.empty() || Error != std::errc{} || End != Number.data() + Number.size() || !std::isfinite(Parsed)) {
        return Fail(ErrorCode::InvalidData, std::format("{}, got \"{}\"", Expected, *Text));
    }
    return ui::UiLength{.Kind = ParsedUnit, .Value = Parsed};
}

Json FieldCodec<ui::UiBindSource>::ToJson(const ui::UiBindSource& Value) {
    if (Value.Field.empty()) {
        return std::string(Value.Resource.GetText());
    }
    return std::format("{}.{}", Value.Resource.GetText(), Value.Field);
}

Result<ui::UiBindSource> FieldCodec<ui::UiBindSource>::FromJson(const Json& Value) {
    const std::string* Text = Value.AsString();
    if (Text == nullptr) {
        return Fail(ErrorCode::InvalidData, R"(expected a source such as "InteractionPrompt.text" or "item.name")");
    }
    const usize Dot = Text->find('.');
    ui::UiBindSource Parsed{
        .Resource = StringId::FromText(std::string_view(*Text).substr(0, Dot)),
        .Field = Dot == std::string::npos ? std::string() : Text->substr(Dot + 1),
    };
    const bool Item = Parsed.Resource == ui::UiListItemSource;
    if (Parsed.Resource.IsEmpty() || (Dot != std::string::npos && Parsed.Field.empty()) ||
        Parsed.Field.find('.') != std::string::npos || (!Item && Parsed.Field.empty())) {
        return Fail(
            ErrorCode::InvalidData,
            std::format(R"('{}' is not a source: "Resource.field", "item" or "item.field")", *Text)
        );
    }
    return Parsed;
}

namespace {

struct BindTargetName {
    ui::UiBindTarget Target;
    std::string_view Name;
};

constexpr std::array<BindTargetName, 28> NamedTargets = {{
    {.Target = ui::UiBindTarget::TextKey, .Name = "Text.key"},
    {.Target = ui::UiBindTarget::TextStyle, .Name = "Text.style"},
    {.Target = ui::UiBindTarget::PanelStyle, .Name = "Panel.style"},
    {.Target = ui::UiBindTarget::ButtonStyle, .Name = "Button.style"},
    {.Target = ui::UiBindTarget::Image, .Name = "ImageNode.image"},
    {.Target = ui::UiBindTarget::Visibility, .Name = "Visibility.value"},
    {.Target = ui::UiBindTarget::WorldAnchor, .Name = "UiWorldAnchor.position"},
    {.Target = ui::UiBindTarget::CheckboxChecked, .Name = "Checkbox.checked"},
    {.Target = ui::UiBindTarget::SliderValue, .Name = "Slider.value"},
    {.Target = ui::UiBindTarget::SliderEndless, .Name = "Slider.endless"},
    {.Target = ui::UiBindTarget::DropdownSelected, .Name = "Dropdown.selected"},
    {.Target = ui::UiBindTarget::TextInputText, .Name = "TextInput.text"},
    {.Target = ui::UiBindTarget::NodeLeft, .Name = "Node.left"},
    {.Target = ui::UiBindTarget::NodeTop, .Name = "Node.top"},
    {.Target = ui::UiBindTarget::NodeWidth, .Name = "Node.width"},
    {.Target = ui::UiBindTarget::NodeHeight, .Name = "Node.height"},
    {.Target = ui::UiBindTarget::NodeDisplay, .Name = "Node.display"},
    {.Target = ui::UiBindTarget::ButtonDisabled, .Name = "Button.disabled"},
    {.Target = ui::UiBindTarget::DragPayload, .Name = "DragSource.payload"},
    {.Target = ui::UiBindTarget::Texture, .Name = "TextureNode.texture"},
    {.Target = ui::UiBindTarget::Drawing, .Name = "DrawingNode.drawing"},
    {.Target = ui::UiBindTarget::TransformTranslation, .Name = "UiTransform.translation_pixels"},
    {.Target = ui::UiBindTarget::TransformScale, .Name = "UiTransform.scale"},
    {.Target = ui::UiBindTarget::TransformRotation, .Name = "UiTransform.rotation"},
    {.Target = ui::UiBindTarget::Opacity, .Name = "UiOpacity.value"},
    {.Target = ui::UiBindTarget::ClipPlayCount, .Name = "UiClip.play_count"},
    {.Target = ui::UiBindTarget::TextVisibleRatio, .Name = "TextLayout.visible_ratio"},
    {.Target = ui::UiBindTarget::RadialFraction, .Name = "UiRadialFill.fraction"},
}};
constexpr std::string_view TextArgPrefix = "Text.args.";

}  // namespace

Json FieldCodec<ui::UiBinding>::ToJson(const ui::UiBinding& Value) {
    std::string To;
    if (Value.To == ui::UiBindTarget::TextArg) {
        To = std::format("{}{}", TextArgPrefix, Value.ArgName);
    } else {
        for (const BindTargetName& Named : NamedTargets) {
            if (Named.Target == Value.To) {
                To = std::string(Named.Name);
            }
        }
    }
    Json Out = Json::MakeObject();
    Out["to"] = To;
    Out["from"] = FieldCodec<ui::UiBindSource>::ToJson(Value.From);
    return Out;
}

Result<ui::UiBinding> FieldCodec<ui::UiBinding>::FromJson(const Json& Value) {
    const std::string* To = Value["to"].AsString();
    if (!Value.IsObject() || Value.Size() != 2 || To == nullptr || !Value.Contains("from")) {
        return Fail(ErrorCode::InvalidData, R"(expected {"to": "Text.args.ammo", "from": "PlayerAmmo.current"})");
    }
    ui::UiBinding Parsed;
    if (To->starts_with(TextArgPrefix) && To->size() > TextArgPrefix.size()) {
        Parsed.To = ui::UiBindTarget::TextArg;
        Parsed.ArgName = To->substr(TextArgPrefix.size());
    } else {
        const auto Named = std::ranges::find(NamedTargets, std::string_view(*To), &BindTargetName::Name);
        if (Named == NamedTargets.end()) {
            std::string Message = std::format("'{}' is not a target: {}<name>", *To, TextArgPrefix);
            for (const BindTargetName& Target : NamedTargets) {
                Message += std::format(", {}", Target.Name);
            }
            return Fail(ErrorCode::InvalidData, std::move(Message));
        }
        Parsed.To = Named->Target;
    }
    Result<ui::UiBindSource> From = FieldCodec<ui::UiBindSource>::FromJson(Value["from"]);
    if (!From) {
        return Fail(std::move(From).error());
    }
    Parsed.From = std::move(*From);
    return Parsed;
}

Json FieldCodec<ui::UiClipKey>::ToJson(const ui::UiClipKey& Value) {
    Json Out = Json::MakeObject();
    Out["time_sec"] = FieldCodec<f32>::ToJson(Value.TimeSec);
    Out["translation_pixels"] = FieldCodec<Vec2>::ToJson(Value.TranslationPixels);
    Out["scale"] = FieldCodec<Vec2>::ToJson(Value.Scale);
    Out["rotation"] = FieldCodec<Degrees>::ToJson(Value.Rotation);
    Out["opacity"] = FieldCodec<f32>::ToJson(Value.Opacity);
    for (const auto& [Name, Color] : {
             std::pair{"fill_color", &Value.FillColor},
             std::pair{"border_color", &Value.BorderColor},
             std::pair{"text_color", &Value.TextColor},
         }) {
        if (Color->has_value()) {
            Out[Name] = FieldCodec<Vec4>::ToJson(**Color);
        }
    }
    Out["easing"] = FieldCodec<ui::UiEasing>::ToJson(Value.Easing);
    return Out;
}

Result<ui::UiClipKey> FieldCodec<ui::UiClipKey>::FromJson(const Json& Value) {
    if (!Value.IsObject()) {
        return Fail(
            ErrorCode::InvalidData,
            R"(expected a key such as {"time_sec": 1, "translation_pixels": [100, 0]})"
        );
    }
    JsonObjectReader Reader(Value, "UiClip key");
    ui::UiClipKey Parsed;
    Reader.Read("time_sec", Parsed.TimeSec);
    Reader.Read("translation_pixels", Parsed.TranslationPixels);
    Reader.Read("scale", Parsed.Scale);
    Reader.Read("rotation", Parsed.Rotation.Value);
    Reader.Read("opacity", Parsed.Opacity);
    Reader.Read("fill_color", Parsed.FillColor);
    Reader.Read("border_color", Parsed.BorderColor);
    Reader.Read("text_color", Parsed.TextColor);
    Reader.Read("easing", Parsed.Easing);
    if (Result<void> Read = Reader.Finish(); !Read) {
        return Fail(std::move(Read).error());
    }
    if (Parsed.TimeSec < 0.0f || Parsed.Opacity < 0.0f || Parsed.Opacity > 1.0f) {
        return Fail(ErrorCode::InvalidData, "UiClip key: time_sec is at least 0 and opacity is from 0 to 1");
    }
    return Parsed;
}

Json FieldCodec<ui::UiTextArgs>::ToJson(const ui::UiTextArgs& Value) {
    Json Out = Json::MakeObject();
    for (const auto& [Name, Argument] : Value.Values) {
        Out[Name] = Argument;
    }
    return Out;
}

Result<ui::UiTextArgs> FieldCodec<ui::UiTextArgs>::FromJson(const Json& Value) {
    if (!Value.IsObject()) {
        return Fail(ErrorCode::InvalidData, R"(expected an object of named values, such as {"ammo": 12})");
    }
    ui::UiTextArgs Parsed;
    for (const auto& [Name, Argument] : Value.Members()) {
        if (!Argument.IsString() && !Argument.IsNumber() && !Argument.IsBool()) {
            return Fail(
                ErrorCode::InvalidData,
                std::format("argument '{}': expected a string, number or boolean", Name)
            );
        }
        Parsed.Set(Name, Argument);
    }
    return Parsed;
}

}  // namespace plana::core

namespace plana::ui {

void UiTextArgs::Set(std::string_view Name, core::Json Value) {
    const auto Found = std::ranges::lower_bound(Values, Name, std::less<>{}, [](const auto& Entry) -> std::string_view {
        return Entry.first;
    });
    if (Found != Values.end() && Found->first == Name) {
        Found->second = std::move(Value);
        return;
    }
    Values.emplace(Found, std::string(Name), std::move(Value));
}

const core::Json* UiTextArgs::Find(std::string_view Name) const noexcept {
    const auto Found = std::ranges::lower_bound(Values, Name, std::less<>{}, [](const auto& Entry) -> std::string_view {
        return Entry.first;
    });
    return Found != Values.end() && Found->first == Name ? &Found->second : nullptr;
}

std::string UiTextArgs::FormatValue(const core::Json& Value) {
    if (const std::string* Text = Value.AsString(); Text != nullptr) {
        return *Text;
    }
    if (const std::optional<bool> Flag = Value.AsBool(); Flag.has_value()) {
        return *Flag ? "true" : "false";
    }
    if (const std::optional<i64> Whole = Value.AsI64(); Whole.has_value()) {
        return std::format("{}", *Whole);
    }
    if (const std::optional<u64> Large = Value.AsU64(); Large.has_value()) {
        return std::format("{}", *Large);
    }
    return std::format("{}", Value.AsF64().value_or(0.0));
}

const core::TypeDescriptor& NodeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<NodeComponent>("A UI box laid out by flexbox inside its parent or the safe area")
            .Field("Display", &NodeComponent::Display)
            .Describe("None removes it and children; Visibility Hidden keeps their space")
            .Field("PositionType", &NodeComponent::PositionType)
            .Describe("Relative or Absolute")
            .Field("Left", &NodeComponent::Left)
            .Describe("Offset from the left edge")
            .Field("Right", &NodeComponent::Right)
            .Describe("Offset from the right edge")
            .Field("Top", &NodeComponent::Top)
            .Describe("Offset from the top edge")
            .Field("Bottom", &NodeComponent::Bottom)
            .Describe("Offset from the bottom edge")
            .Field("Width", &NodeComponent::Width)
            .Field("Height", &NodeComponent::Height)
            .Field("MinWidth", &NodeComponent::MinWidth)
            .Field("MinHeight", &NodeComponent::MinHeight)
            .Field("MaxWidth", &NodeComponent::MaxWidth)
            .Field("MaxHeight", &NodeComponent::MaxHeight)
            .Field("FlexDirection", &NodeComponent::FlexDirection)
            .Field("FlexWrap", &NodeComponent::FlexWrap)
            .Field("FlexGrowFactor", &NodeComponent::FlexGrowFactor)
            .Describe("Share of the parent's spare main-axis space")
            .AtLeast(0.0)
            .Field("FlexShrinkFactor", &NodeComponent::FlexShrinkFactor)
            .Describe("Share of the parent's main-axis overflow it gives up")
            .AtLeast(0.0)
            .Field("FlexBasis", &NodeComponent::FlexBasis)
            .Field("AlignItems", &NodeComponent::AlignItems)
            .Field("AlignSelf", &NodeComponent::AlignSelf)
            .Field("AlignContent", &NodeComponent::AlignContent)
            .Field("JustifyContent", &NodeComponent::JustifyContent)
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
            .Field("BorderRadiusPixels", &NodeComponent::BorderRadiusPixels)
            .Describe("Corner radii: top-left, top-right, bottom-right, bottom-left")
            .AtLeast(0.0)
            .Field("OverflowX", &NodeComponent::OverflowX)
            .Field("OverflowY", &NodeComponent::OverflowY)
            .Build();
    return Description;
}

const core::TypeDescriptor& UiBindComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiBindComponent>("Copies game resource fields into this entity's UI fields")
            .Requires<NodeComponent>()
            .Field("Bindings", &UiBindComponent::Bindings)
            .Describe("{to, from} pairs")
            .Build();
    return Description;
}

const core::TypeDescriptor& UiListComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiListComponent>("One copy of a template as children for each item of a game array")
            .Requires<NodeComponent>()
            .Field("From", &UiListComponent::From)
            .Describe("Array field, such as Inventory.items")
            .Field("Template", &UiListComponent::Template)
            .Describe("Item .ui.json file")
            .Field("ItemTemplates", &UiListComponent::ItemTemplates)
            .Describe(
                "Other item files an item object picks by naming one in its \"template\" field (an editor's bool and "
                "number rows); other items use Template"
            )
            .Field("Virtual", &UiListComponent::Virtual)
            .Describe(
                "Makes only the rows in view: the list scrolls (overflow_y Scroll, ScrollPosition) and every "
                "template's "
                "root has the same fixed px height"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& TextInputComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TextInputComponent>("A Button a person types text into")
            .Requires<ButtonComponent, ScrollPositionComponent>()
            .ConflictsWith<CheckboxComponent, SliderComponent, DropdownComponent>()
            .Field("Text", &TextInputComponent::Text)
            .Describe("What was typed; bind it to the game's value (not written while the field is being edited)")
            .Field("MaxCharacters", &TextInputComponent::MaxCharacters)
            .Describe("Most characters Text takes")
            .Field("Style", &TextInputComponent::Style)
            .Describe("A text input style name (caret and selection)")
            .Field("ClearOnCancel", &TextInputComponent::ClearOnCancel)
            .Describe("Cancel (Escape) also empties it, as a search field does")
            .Field("SelectOnClick", &TextInputComponent::SelectOnClick)
            .Describe("The first click selects all of the text, so typing replaces it, as in a number field")
            .Field("ClearOnSubmit", &TextInputComponent::ClearOnSubmit)
            .Describe("Submitting (Enter) empties it and typing goes on, as in a chat")
            .Field("MultiLine", &TextInputComponent::MultiLine)
            .Describe("Shift+Enter starts a new line; its Text child wraps when its TextLayout does")
            .Field("ReadOnly", &TextInputComponent::ReadOnly)
            .Describe("Its text can be selected and copied, but not changed")
            .Build();
    return Description;
}

const core::TypeDescriptor& TextInputRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TextInputRuntimeComponent>("A TextInput's editing state")
            .Field("Editing", &TextInputRuntimeComponent::Editing)
            .Field("CaretByte", &TextInputRuntimeComponent::CaretByte)
            .Describe("Caret, a byte offset into Text")
            .Field("AnchorByte", &TextInputRuntimeComponent::AnchorByte)
            .Describe("Other end of the selection, a byte offset into Text")
            .Field("Composition", &TextInputRuntimeComponent::Composition)
            .Describe("The IME's unfinished text at the caret")
            .Field("Typed", &TextInputRuntimeComponent::Typed)
            .Describe("The text was changed since editing began")
            .Field("ByPointer", &TextInputRuntimeComponent::ByPointer)
            .Describe("Editing began with a click, so ending it gives up the focus")
            .Field("CaretMovedSec", &TextInputRuntimeComponent::CaretMovedSec)
            .Describe("UI clock time of the last edit, which restarts the caret's blink")
            .Build();
    return Description;
}

const core::TypeDescriptor& UiTreeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiTreeComponent>("A virtual UiList of tree items that expand and collapse")
            .Requires<UiListComponent>()
            .Field("IndentPixels", &UiTreeComponent::IndentPixels)
            .Describe("Indent per depth level, reference pixels")
            .Build();
    return Description;
}

const core::TypeDescriptor& UiTreeRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiTreeRuntimeComponent>("Which items of a UiTree are expanded")
            .Field("Expanded", &UiTreeRuntimeComponent::Expanded)
            .Describe("Array indexes of the expanded items")
            .Build();
    return Description;
}

const core::TypeDescriptor& TreeToggleComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TreeToggleComponent>("The Checkbox that expands its tree row's item")
            .Requires<CheckboxComponent, world::VisibilityComponent>()
            .Build();
    return Description;
}

const core::TypeDescriptor& UiListRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiListRuntimeComponent>("The rows a UiList made")
            .Field("ItemIndexes", &UiListRuntimeComponent::ItemIndexes)
            .Describe("The array item each row shows")
            .Field("TemplateIndexes", &UiListRuntimeComponent::TemplateIndexes)
            .Describe("The file each row copies: 0 for Template, n for ItemTemplates[n - 1]")
            .Field("Keys", &UiListRuntimeComponent::Keys)
            .Describe("What each row is kept by: its item's key, or the item's index")
            .Field("ItemCount", &UiListRuntimeComponent::ItemCount)
            .Describe("Rows the list has: every array item, for a UiTree those whose ancestors are expanded")
            .Field("RowHeightPixels", &UiListRuntimeComponent::RowHeightPixels)
            .Describe("A virtual list's row height in reference pixels; 0 when every item has a row")
            .Build();
    return Description;
}

namespace {

// Sides are left, top, right, bottom.
[[nodiscard]] NodeArea Shrink(const NodeArea& Area, const core::Vec4& Sides) noexcept {
    const core::Vec2 TopLeft{Sides.x, Sides.y};
    const core::Vec2 BottomRight{Sides.z, Sides.w};
    return {
        .MinPixels = Area.MinPixels + TopLeft,
        .SizePixels = glm::max(Area.SizePixels - TopLeft - BottomRight, core::Vec2{0.0f, 0.0f}),
    };
}

}  // namespace

NodeArea NodeRuntimeComponent::InsideBorder() const noexcept {
    return Shrink({.MinPixels = PositionPixels, .SizePixels = SizePixels}, BorderPixels);
}

NodeArea NodeRuntimeComponent::InsidePadding() const noexcept {
    return Shrink(InsideBorder(), PaddingPixels);
}

core::Vec2 NodeRuntimeComponent::ScrollReachPixels() const noexcept {
    return glm::max(ContentSizePixels - InsideBorder().SizePixels, core::Vec2{0.0f, 0.0f});
}

const core::TypeDescriptor& NodeRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<NodeRuntimeComponent>("Where layout put a Node, in display pixels")
            .Field("PositionPixels", &NodeRuntimeComponent::PositionPixels)
            .Describe("Top-left corner")
            .Field("SizePixels", &NodeRuntimeComponent::SizePixels)
            .Field("BorderPixels", &NodeRuntimeComponent::BorderPixels)
            .Describe("Left, top, right, bottom")
            .Field("PaddingPixels", &NodeRuntimeComponent::PaddingPixels)
            .Describe("Left, top, right, bottom")
            .Field("BorderRadiusPixels", &NodeRuntimeComponent::BorderRadiusPixels)
            .Describe("Top-left, top-right, bottom-right, bottom-left")
            .Field("Shown", &NodeRuntimeComponent::Shown)
            .Describe("Drawn: displayed and visible up the parent chain")
            .Field("StackIndex", &NodeRuntimeComponent::StackIndex)
            .Describe("Draw order, 0 first")
            .Field("ClipMinPixels", &NodeRuntimeComponent::ClipMinPixels)
            .Describe("Top-left of the drawn area")
            .Field("ClipMaxPixels", &NodeRuntimeComponent::ClipMaxPixels)
            .Describe("Bottom-right of the drawn area")
            .Field("ContentSizePixels", &NodeRuntimeComponent::ContentSizePixels)
            .Describe("Extent of the children")
            .Field("ScrollOffsetPixels", &NodeRuntimeComponent::ScrollOffsetPixels)
            .Describe("Applied scroll")
            .Field("DrawCenterPixels", &NodeRuntimeComponent::DrawCenterPixels)
            .Describe("Center after UiTransforms")
            .Field("DrawScale", &NodeRuntimeComponent::DrawScale)
            .Field("DrawRotation", &NodeRuntimeComponent::DrawRotation)
            .Field("DrawOpacity", &NodeRuntimeComponent::DrawOpacity)
            .Build();
    return Description;
}

const core::TypeDescriptor& PanelComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<PanelComponent>("Fill and border color of a Node, from a panel style")
            .Requires<NodeComponent>()
            .Field("Style", &PanelComponent::Style)
            .Describe("Panel style name (ui style files)")
            .Build();
    return Description;
}

const core::TypeDescriptor& ScrollPositionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ScrollPositionComponent>("How far a scrolling Node moved its children")
            .Requires<NodeComponent>()
            .Field("OffsetPixels", &ScrollPositionComponent::OffsetPixels)
            .Describe("Right and down, in reference pixels")
            .Field("Bar", &ScrollPositionComponent::Bar)
            .Describe(
                "scroll_bar_styles name of the bar drawn while the content is taller than the box, its width kept free "
                "on the right; empty = none"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ImageNodeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ImageNodeComponent>("An image stretched over the Node's box")
            .Requires<NodeComponent>()
            .Field("Image", &ImageNodeComponent::Image)
            .Describe("Cooked texture key")
            .Field("Color", &ImageNodeComponent::Color)
            .Describe("Palette color (ui style files) the image is multiplied with; empty = as it is")
            .Build();
    return Description;
}

const core::TypeDescriptor& InputPromptComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<InputPromptComponent>("The key image of an input action for the device in use")
            .Requires<ImageNodeComponent>()
            .Field("Action", &InputPromptComponent::Action)
            .Describe("Input action name from input_bindings")
            .Build();
    return Description;
}

const core::TypeDescriptor& VideoNodeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<VideoNodeComponent>("A video played over the Node's box while it is drawn")
            .Requires<NodeComponent>()
            .Field("Video", &VideoNodeComponent::Video)
            .Describe("Cooked video key")
            .Field("Loop", &VideoNodeComponent::Loop)
            .Describe("Start over at the end")
            .Field("FinishedAction", &VideoNodeComponent::FinishedAction)
            .Describe("A UI action the game registered, asked for once when a video that does not loop ends")
            .Build();
    return Description;
}

const core::TypeDescriptor& UiTransformComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiTransformComponent>("Moves, scales and turns a Node after layout")
            .Requires<NodeComponent>()
            .Field("TranslationPixels", &UiTransformComponent::TranslationPixels)
            .Describe("Reference pixels, right and down")
            .Field("Scale", &UiTransformComponent::Scale)
            .Field("Rotation", &UiTransformComponent::Rotation)
            .Describe("Clockwise")
            .Build();
    return Description;
}

const core::TypeDescriptor& UiRadialFillComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiRadialFillComponent>(
            "Shows a clock-like slice of a Node's own panel color, border and image"
        )
            .Requires<NodeComponent>()
            .Field("Fraction", &UiRadialFillComponent::Fraction)
            .Describe("0 nothing, 1 the whole circle")
            .Range(0.0, 1.0)
            .Field("Start", &UiRadialFillComponent::Start)
            .Describe("Where it begins, clockwise from the top")
            .Build();
    return Description;
}

const core::TypeDescriptor& UiWorldAnchorComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiWorldAnchorComponent>("Places a Node over a point of the game world")
            .Requires<NodeComponent>()
            .Field("Position", &UiWorldAnchorComponent::Position)
            .Describe("World point, meters")
            .Field("MaxDistanceM", &UiWorldAnchorComponent::MaxDistanceM)
            .Describe("Hidden farther from the camera; 0: no limit")
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& UiOpacityComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiOpacityComponent>("How opaque a Node and its children draw")
            .Requires<NodeComponent>()
            .Field("Value", &UiOpacityComponent::Value)
            .Describe("0 invisible, 1 opaque")
            .Range(0.0, 1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& UiTransitionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiTransitionComponent>("Eases transform, opacity and style color changes")
            .Requires<NodeComponent>()
            .Field("DurationSec", &UiTransitionComponent::DurationSec)
            .Describe("UI clock seconds")
            .Range(0.001, 60.0)
            .Field("Easing", &UiTransitionComponent::Easing)
            .Build();
    return Description;
}

const core::TypeDescriptor& UiTransitionRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiTransitionRuntimeComponent>("Where a UiTransition is")
            .Field("StartSec", &UiTransitionRuntimeComponent::StartSec)
            .Build();
    return Description;
}

const core::TypeDescriptor& UiClipComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiClipComponent>("Keyframes that move, scale, turn and fade a Node on the UI clock")
            .Requires<NodeComponent>()
            .Field("Keys", &UiClipComponent::Keys)
            .Describe("In time order")
            .Field("Loop", &UiClipComponent::Loop)
            .Describe("Start over after the last key; otherwise hold it")
            .Field("Autoplay", &UiClipComponent::Autoplay)
            .Describe("Off holds the last key until PlayCount changes")
            .Field("PlayCount", &UiClipComponent::PlayCount)
            .Describe("Plays the keys again whenever this changes")
            .Build();
    return Description;
}

const core::TypeDescriptor& UiClipRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description = core::TypeBuilder<UiClipRuntimeComponent>("Where a UiClip is")
                                                        .Field("StartSec", &UiClipRuntimeComponent::StartSec)
                                                        .Build();
    return Description;
}

const core::TypeDescriptor& ButtonComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ButtonComponent>("A Node players press: click, or confirm while focused")
            .Requires<NodeComponent>()
            .Field("Style", &ButtonComponent::Style)
            .Describe("A button style name")
            .Field("Disabled", &ButtonComponent::Disabled)
            .Describe("Shown disabled; asks nothing")
            .Build();
    return Description;
}

const core::TypeDescriptor& InteractionRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<InteractionRuntimeComponent>("Where the pointer is on a Button")
            .Field("Value", &InteractionRuntimeComponent::Value)
            .Field("PointedSec", &InteractionRuntimeComponent::PointedSec)
            .Build();
    return Description;
}

const core::TypeDescriptor& UiActionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<UiActionComponent>("The game action a Button asks for when pressed")
            .Requires<ButtonComponent>()
            .Field("Name", &UiActionComponent::Name)
            .Describe("A name the game registered")
            .Build();
    return Description;
}

const core::TypeDescriptor& CheckboxComponent::DescribeType() {
    static const core::TypeDescriptor Description = core::TypeBuilder<CheckboxComponent>("A Button that is on or off")
                                                        .Requires<ButtonComponent>()
                                                        .ConflictsWith<SliderComponent, DropdownComponent>()
                                                        .Field("Checked", &CheckboxComponent::Checked)
                                                        .Describe("Bind it to the game's value")
                                                        .Field("Style", &CheckboxComponent::Style)
                                                        .Describe("A checkbox style name")
                                                        .Build();
    return Description;
}

f32 SliderComponent::Clamp(f32 Asked) const noexcept {
    if (!(Max > Min) || !std::isfinite(Asked)) {
        return Min;
    }
    if (Endless) {
        return Asked;
    }
    f32 Clamped = std::clamp(Asked, Min, Max);
    if (Step > 0.0f) {
        Clamped = std::min(Min + (std::round((Clamped - Min) / Step) * Step), Max);
    }
    return Clamped;
}

f32 SliderComponent::Fraction() const noexcept {
    return Max > Min ? std::clamp((Value - Min) / (Max - Min), 0.0f, 1.0f) : 0.0f;
}

const core::TypeDescriptor& SliderComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SliderComponent>("A Button that holds a number from Min to Max")
            .Requires<ButtonComponent>()
            .ConflictsWith<DropdownComponent>()
            .Field("Min", &SliderComponent::Min)
            .Field("Max", &SliderComponent::Max)
            .Describe("Above Min")
            .Field("Step", &SliderComponent::Step)
            .Describe("0: any value")
            .AtLeast(0.0)
            .Field("Value", &SliderComponent::Value)
            .Describe("Bind it to the game's value")
            .Field("Endless", &SliderComponent::Endless)
            .Describe(
                "A drag goes on past both ends: bind Value to the middle and use how far the action's number is from it"
            )
            .Field("Style", &SliderComponent::Style)
            .Describe("A slider style name")
            .Build();
    return Description;
}

const core::TypeDescriptor& DropdownComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DropdownComponent>("A Button that opens a list of choices")
            .Requires<ButtonComponent>()
            .Field("Selected", &DropdownComponent::Selected)
            .Describe("The chosen option's index")
            .Build();
    return Description;
}

const core::TypeDescriptor& DropdownRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DropdownRuntimeComponent>("Whether a Dropdown's list is open")
            .Field("Open", &DropdownRuntimeComponent::Open)
            .Build();
    return Description;
}

const core::TypeDescriptor& PopupComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<PopupComponent>("The list its parent Dropdown or Menu opens")
            .Requires<NodeComponent, GlobalZIndexComponent>()
            .Build();
    return Description;
}

const core::TypeDescriptor& MenuComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<MenuComponent>("A Button that opens a list of Buttons, each with its own action")
            .Requires<ButtonComponent>()
            .ConflictsWith<CheckboxComponent, SliderComponent, DropdownComponent>()
            .Field("AtPointer", &MenuComponent::AtPointer)
            .Describe("Opens at the pointer on a right click on a list row under its parent Node")
            .Build();
    return Description;
}

const core::TypeDescriptor& MenuRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<MenuRuntimeComponent>("Whether a Menu's list is open")
            .Field("Open", &MenuRuntimeComponent::Open)
            .Build();
    return Description;
}

const core::TypeDescriptor& TooltipComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TooltipComponent>(
            "Shown while the pointer rests on its parent Button, moved to stay inside the display"
        )
            .Requires<NodeComponent, GlobalZIndexComponent>()
            .Field("DelaySec", &TooltipComponent::DelaySec)
            .Describe("How long the pointer rests there first")
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& TabsComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TabsComponent>("Shows one of its TabPage children")
            .Requires<NodeComponent>()
            .Field("Selected", &TabsComponent::Selected)
            .Describe("The shown TabPage's name")
            .Build();
    return Description;
}

const core::TypeDescriptor& TabPageComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TabPageComponent>("A page of its parent Tabs, shown while selected")
            .Requires<NodeComponent>()
            .Field("Name", &TabPageComponent::Name)
            .Build();
    return Description;
}

const core::TypeDescriptor& TabButtonComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TabButtonComponent>("A Button that selects a page of the Tabs it is in")
            .Requires<ButtonComponent>()
            .ConflictsWith<CheckboxComponent, SliderComponent, DropdownComponent, MenuComponent>()
            .Field("Page", &TabButtonComponent::Page)
            .Describe("A TabPage name of those Tabs")
            .Build();
    return Description;
}

const core::TypeDescriptor& SplitterComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SplitterComponent>("A Button dragged to resize a sibling Node")
            .Requires<ButtonComponent>()
            .ConflictsWith<CheckboxComponent, SliderComponent, DropdownComponent, MenuComponent>()
            .Field("Target", &SplitterComponent::Target)
            .Describe("Sibling Node it resizes (its name in .ui.json, or UUID)")
            .Field("MinPixels", &SplitterComponent::MinPixels)
            .Describe("Smallest size of Target, reference pixels")
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& SplitterRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SplitterRuntimeComponent>("A Splitter's drag in progress")
            .Field("Dragging", &SplitterRuntimeComponent::Dragging)
            .Field("StartPointerPixels", &SplitterRuntimeComponent::StartPointerPixels)
            .Field("StartSizePixels", &SplitterRuntimeComponent::StartSizePixels)
            .Field("LargestPixels", &SplitterRuntimeComponent::LargestPixels)
            .Field("Direction", &SplitterRuntimeComponent::Direction)
            .Build();
    return Description;
}

const core::TypeDescriptor& TextureNodeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TextureNodeComponent>("A Node filled with a texture its program names")
            .Requires<NodeComponent>()
            .Field("Texture", &TextureNodeComponent::Texture)
            .Describe("Name the program sets with UiWorld::SetTexture")
            .Build();
    return Description;
}

const core::TypeDescriptor& DrawingNodeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DrawingNodeComponent>("A Node that shows shapes its program draws, such as a graph")
            .Requires<NodeComponent>()
            .Field("Drawing", &DrawingNodeComponent::Drawing)
            .Describe("Name the program sets with UiWorld::SetDrawing")
            .Build();
    return Description;
}

const core::TypeDescriptor& DragSourceComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DragSourceComponent>("A Button dragged onto a DropTarget")
            .Requires<ButtonComponent>()
            .Field("Payload", &DragSourceComponent::Payload)
            .Describe("Text the drop target's action gets")
            .Build();
    return Description;
}

const core::TypeDescriptor& DropTargetComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DropTargetComponent>("A Node that takes a DragSource's drop")
            .Requires<NodeComponent>()
            .Field("Action", &DropTargetComponent::Action)
            .Describe("A name the game registered; gets the Payload as text")
            .Build();
    return Description;
}

const core::TypeDescriptor& GlobalZIndexComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GlobalZIndexComponent>("Draws over the rest of its screen, unclipped")
            .Requires<NodeComponent>()
            .Field("Value", &GlobalZIndexComponent::Value)
            .Build();
    return Description;
}

const core::TypeDescriptor& ZIndexComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ZIndexComponent>("Draw order among siblings: higher draws on top")
            .Requires<NodeComponent>()
            .Field("Value", &ZIndexComponent::Value)
            .Build();
    return Description;
}

const core::TypeDescriptor& TextComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TextComponent>("Text from the string table shown in a Node")
            .Requires<NodeComponent>()
            .Field("Key", &TextComponent::Key)
            .Describe("String table key, such as hud.ammo; empty = no text")
            .Field("Args", &TextComponent::Args)
            .Describe("Values of the string's {name} places")
            .Field("Style", &TextComponent::Style)
            .Describe("Text style name (ui style files)")
            .Build();
    return Description;
}

const core::TypeDescriptor& TextLayoutComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TextLayoutComponent>("How a Text's lines break and align")
            .Requires<TextComponent>()
            .Field("Justify", &TextLayoutComponent::Justify)
            .Field("LineBreak", &TextLayoutComponent::LineBreak)
            .Field("VisibleRatio", &TextLayoutComponent::VisibleRatio)
            .Describe("How much of the text is drawn from its start, 0 to 1; the lines keep their place")
            .Build();
    return Description;
}

const core::TypeDescriptor& TextRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TextRuntimeComponent>("A Text after the string table and layout")
            .Field("Style", &TextRuntimeComponent::Style)
            .Field("String", &TextRuntimeComponent::String)
            .Describe("What the Text reads now")
            .Field("SizePixels", &TextRuntimeComponent::SizePixels)
            .Describe("Extent of the laid-out text")
            .Field("LineCount", &TextRuntimeComponent::LineCount)
            .Build();
    return Description;
}

}  // namespace plana::ui
