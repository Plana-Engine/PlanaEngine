#include "plana/ui/UiStyle.h"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Reflection.h"
#include "plana/core/UnknownName.h"

namespace plana::ui {

namespace {

constexpr std::array<std::string_view, 8> Sections = {
    "palette",
    "text_styles",
    "panel_styles",
    "button_styles",
    "checkbox_styles",
    "slider_styles",
    "text_input_styles",
    "scroll_bar_styles"
};

using Problems = std::vector<core::Error>;

void AddProblem(Problems& Out, std::string Message) {
    Out.push_back(core::Error{.Code = core::ErrorCode::InvalidData, .Message = std::move(Message)});
}

std::array<core::Json, Sections.size()> MergeFiles(std::span<const core::Json> Files, Problems& Out) {
    std::array<core::Json, Sections.size()> Merged;
    for (core::Json& Section : Merged) {
        Section = core::Json::MakeObject();
    }
    for (const core::Json& File : Files) {
        if (!File.IsObject()) {
            AddProblem(Out, "a style file is one JSON object");
            continue;
        }
        for (const auto& [Key, Value] : File.Members()) {
            const auto Found = std::ranges::find(Sections, Key);
            if (Found == Sections.end()) {
                AddProblem(Out, core::DescribeUnknownName("key", Key, Sections));
                continue;
            }
            if (!Value.IsObject()) {
                AddProblem(Out, std::format("'{}' is an object of names", Key));
                continue;
            }
            core::Json& Section = Merged[static_cast<usize>(Found - Sections.begin())];
            for (const auto& [Name, Entry] : Value.Members()) {
                Section[Name] = Entry;
            }
        }
    }
    return Merged;
}

void ReadColor(
    core::JsonObjectReader& Reader,
    std::string_view Key,
    const UiStyles& Styles,
    std::optional<core::Vec4>& Out
) {
    std::string Name;
    if (!Reader.Has(Key)) {
        return;
    }
    Reader.Read(Key, Name);
    if (Reader.HasError()) {
        return;
    }
    const core::Vec4* Found = Styles.FindColor(core::StringId::FromText(Name));
    if (Found == nullptr) {
        Reader.Fail(Key, std::format("'{}' is not a palette color", Name));
        return;
    }
    Out = *Found;
}

template <typename StyleType>
using StyleMap = std::unordered_map<core::StringId, StyleType, core::StringIdHasher>;

template <typename StyleType>
const StyleType* FindStyle(const StyleMap<StyleType>& Map, core::StringId Name) {
    const auto Found = Map.find(Name);
    return Found != Map.end() ? &Found->second : nullptr;
}

// A style that is wrong keeps what it was in Previous.
template <typename StyleType>
void AddStyle(
    std::string_view Name,
    core::Result<StyleType> Read,
    const StyleMap<StyleType>& Previous,
    StyleMap<StyleType>& Out,
    Problems& Wrong
) {
    const core::StringId Id = core::StringId::FromText(Name);
    if (Read) {
        Out.insert_or_assign(Id, *std::move(Read));
        return;
    }
    Wrong.push_back(std::move(Read).error());
    if (const StyleType* Kept = FindStyle(Previous, Id); Kept != nullptr) {
        Out.insert_or_assign(Id, *Kept);
    }
}

core::Result<core::Vec4> ReadPaletteColor(std::string_view Name, const core::Json& Value) {
    const core::Json Wrapped = core::Json{{"color", Value}};
    core::JsonObjectReader Reader(Wrapped, std::format("palette.{}", Name));
    core::Vec4 Color{};
    Reader.ReadRequired("color", Color);
    if (!Reader.Finish()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("palette '{}': a color is [r, g, b, a]", Name));
    }
    return Color;
}

UiTextStyle ReadTextStyle(core::JsonObjectReader& Reader, const UiStyles& Styles) {
    UiTextStyle Style;
    Reader.Read("font", Style.Font);
    Reader.Read("size_pixels", Style.SizePixels);
    Reader.Read("line_height_factor", Style.LineHeightFactor);
    std::optional<core::Vec4> Color;
    if (!Reader.Has("color")) {
        Reader.Fail("color", "is required");
    }
    ReadColor(Reader, "color", Styles, Color);
    std::optional<core::Vec4> OutlineColor;
    ReadColor(Reader, "outline_color", Styles, OutlineColor);
    Reader.Read("outline_pixels", Style.OutlinePixels);
    if (Style.SizePixels <= 0.0f || Style.LineHeightFactor <= 0.0f) {
        Reader.Fail("size_pixels", "and line_height_factor must be above 0");
    }
    if (OutlineColor.has_value() != (Style.OutlinePixels > 0.0f)) {
        Reader.Fail("outline_pixels", "above 0 goes with an outline_color");
    } else if (Style.OutlinePixels > Style.SizePixels * MaxOutlinePerSize) {
        Reader.Fail("outline_pixels", "is at most a seventh of size_pixels");
    }
    Style.Color = Color.value_or(Style.Color);
    Style.OutlineColor = OutlineColor.value_or(Style.OutlineColor);
    return Style;
}

UiPanelStyle ReadPanelStyle(core::JsonObjectReader& Reader, const UiStyles& Styles) {
    UiPanelStyle Style;
    ReadColor(Reader, "background_color", Styles, Style.BackgroundColor);
    ReadColor(Reader, "background_end_color", Styles, Style.BackgroundEndColor);
    Reader.Read("background_direction", Style.BackgroundDirection);
    if (Style.BackgroundEndColor.has_value() && !Style.BackgroundColor.has_value()) {
        Reader.Fail("background_end_color", "goes with a background_color");
    } else if (Reader.Has("background_direction") && !Style.BackgroundEndColor.has_value()) {
        Reader.Fail("background_direction", "goes with a background_end_color");
    } else if (Style.BackgroundDirection == core::Vec2{0.0f}) {
        Reader.Fail("background_direction", "points somewhere: [0, 1] is down, [1, 0] is right");
    }
    ReadColor(Reader, "border_color", Styles, Style.BorderColor);
    Reader.Read("image", Style.Image);
    Reader.Read("slice_pixels", Style.SlicePixels);
    std::optional<core::Vec4> ImageColor;
    ReadColor(Reader, "image_color", Styles, ImageColor);
    if (Style.SlicePixels.x < 0.0f || Style.SlicePixels.y < 0.0f || Style.SlicePixels.z < 0.0f ||
        Style.SlicePixels.w < 0.0f) {
        Reader.Fail("slice_pixels", "are [left, top, right, bottom], none below 0");
    }
    if (Style.Image.empty() && (Reader.Has("slice_pixels") || ImageColor.has_value())) {
        Reader.Fail("image", "is required with slice_pixels and image_color");
    }
    Style.ImageColor = ImageColor.value_or(Style.ImageColor);
    return Style;
}

UiButtonStyle ReadButtonStyle(core::JsonObjectReader& Reader, const UiStyles& Styles) {
    UiButtonStyle Style;
    for (const UiButtonState State : core::EnumValues<UiButtonState>) {
        const std::string Key = core::JsonKeyFromCppName(core::EnumName(State));
        if (!Reader.Has(Key)) {
            Reader.Fail(Key, "is required (normal, hovered, pressed and disabled)");
            continue;
        }
        Reader.ReadObject(Key, [&](core::JsonObjectReader& Look) {
            std::string Panel;
            std::string Text;
            Look.ReadRequired("panel", Panel);
            Look.ReadRequired("text", Text);
            if (Look.HasError()) {
                return;
            }
            if (Styles.FindPanel(core::StringId::FromText(Panel)) == nullptr) {
                Look.Fail("panel", std::format("'{}' is not a panel style", Panel));
            } else if (Styles.FindText(core::StringId::FromText(Text)) == nullptr) {
                Look.Fail("text", std::format("'{}' is not a text style", Text));
            }
            Style.States[static_cast<usize>(State)] = UiButtonStyle::Look{
                .Panel = core::StringId::FromText(Panel),
                .Text = core::StringId::FromText(Text),
            };
        });
    }
    std::string ClickSound;
    Reader.Read("click_sound", ClickSound);
    if (!ClickSound.empty()) {
        if (const core::Result<void> Checked = core::CheckAssetPathForm(core::AssetPathKind::SoundCue, ClickSound);
            !Checked) {
            Reader.Fail("click_sound", Checked.error().Message);
        }
        Style.ClickSound = core::SoundCuePath(ClickSound);
    }
    return Style;
}

void ReadPanelName(core::JsonObjectReader& Reader, std::string_view Key, const UiStyles& Styles, core::StringId& Out) {
    std::string Name;
    Reader.ReadRequired(Key, Name);
    if (Reader.HasError()) {
        return;
    }
    Out = core::StringId::FromText(Name);
    if (Styles.FindPanel(Out) == nullptr) {
        Reader.Fail(Key, std::format("'{}' is not a panel style", Name));
    }
}

// Pixels, 0 or more.
template <typename SizeType>
void ReadSize(core::JsonObjectReader& Reader, std::string_view Key, SizeType& Out) {
    Reader.Read(Key, Out);
    if (!glm::all(glm::greaterThanEqual(glm::vec<2, f32>(Out), glm::vec<2, f32>(0.0f)))) {
        Reader.Fail(Key, "is in pixels, 0 or more");
    }
}

UiCheckboxStyle ReadCheckboxStyle(core::JsonObjectReader& Reader, const UiStyles& Styles) {
    UiCheckboxStyle Style;
    ReadPanelName(Reader, "box", Styles, Style.Box);
    ReadPanelName(Reader, "check", Styles, Style.Check);
    ReadSize(Reader, "box_size_pixels", Style.BoxSizePixels);
    ReadSize(Reader, "check_inset_pixels", Style.CheckInsetPixels);
    ReadSize(Reader, "corner_radius_pixels", Style.CornerRadiusPixels);
    ReadSize(Reader, "border_pixels", Style.BorderPixels);
    return Style;
}

UiSliderStyle ReadSliderStyle(core::JsonObjectReader& Reader, const UiStyles& Styles) {
    UiSliderStyle Style;
    ReadPanelName(Reader, "track", Styles, Style.Track);
    ReadPanelName(Reader, "fill", Styles, Style.Fill);
    ReadPanelName(Reader, "thumb", Styles, Style.Thumb);
    ReadSize(Reader, "track_thickness_pixels", Style.TrackThicknessPixels);
    ReadSize(Reader, "thumb_size_pixels", Style.ThumbSizePixels);
    ReadSize(Reader, "corner_radius_pixels", Style.CornerRadiusPixels);
    ReadSize(Reader, "border_pixels", Style.BorderPixels);
    return Style;
}

UiTextInputStyle ReadTextInputStyle(core::JsonObjectReader& Reader, const UiStyles& Styles) {
    UiTextInputStyle Style;
    ReadPanelName(Reader, "caret", Styles, Style.Caret);
    ReadPanelName(Reader, "selection", Styles, Style.Selection);
    std::string Placeholder;
    Reader.ReadRequired("placeholder", Placeholder);
    Style.Placeholder = core::StringId::FromText(Placeholder);
    if (!Reader.HasError() && Styles.FindText(Style.Placeholder) == nullptr) {
        Reader.Fail("placeholder", std::format("'{}' is not a text style", Placeholder));
    }
    ReadSize(Reader, "caret_width_pixels", Style.CaretWidthPixels);
    return Style;
}

UiScrollBarStyle ReadScrollBarStyle(core::JsonObjectReader& Reader, const UiStyles& Styles) {
    UiScrollBarStyle Style;
    ReadPanelName(Reader, "track", Styles, Style.Track);
    ReadPanelName(Reader, "thumb", Styles, Style.Thumb);
    ReadPanelName(Reader, "thumb_dragged", Styles, Style.ThumbDragged);
    ReadSize(Reader, "width_pixels", Style.WidthPixels);
    ReadSize(Reader, "min_thumb_pixels", Style.MinThumbPixels);
    ReadSize(Reader, "corner_radius_pixels", Style.CornerRadiusPixels);
    return Style;
}

}  // namespace

const core::Vec4* UiStyles::FindColor(core::StringId Name) const {
    return FindStyle(Palette, Name);
}

const UiTextStyle* UiStyles::FindText(core::StringId Name) const {
    return FindStyle(TextStyles, Name);
}

const UiPanelStyle* UiStyles::FindPanel(core::StringId Name) const {
    return FindStyle(PanelStyles, Name);
}

const UiButtonStyle* UiStyles::FindButton(core::StringId Name) const {
    return FindStyle(ButtonStyles, Name);
}

const UiCheckboxStyle* UiStyles::FindCheckbox(core::StringId Name) const {
    return FindStyle(CheckboxStyles, Name);
}

const UiSliderStyle* UiStyles::FindSlider(core::StringId Name) const {
    return FindStyle(SliderStyles, Name);
}

const UiTextInputStyle* UiStyles::FindTextInput(core::StringId Name) const {
    return FindStyle(TextInputStyles, Name);
}

const UiScrollBarStyle* UiStyles::FindScrollBar(core::StringId Name) const {
    return FindStyle(ScrollBarStyles, Name);
}

UiStylesRead UiStyles::FromJson(std::span<const core::Json> Files, const UiStyles& Previous) {
    UiStylesRead Read;
    UiStyles& Styles = Read.Styles;
    const std::array<core::Json, Sections.size()> Merged = MergeFiles(Files, Read.Problems);
    for (const auto& [Name, Value] : Merged[0].Members()) {
        AddStyle(Name, ReadPaletteColor(Name, Value), Previous.Palette, Styles.Palette, Read.Problems);
    }
    const auto ReadSection = [&]<typename StyleType>(
                                 usize Section,
                                 StyleType (*ReadStyle)(core::JsonObjectReader&, const UiStyles&),
                                 StyleMap<StyleType> UiStyles::* Map
                             ) {
        for (const auto& [Name, Value] : Merged[Section].Members()) {
            core::JsonObjectReader Reader(Value, std::format("{}.{}", Sections[Section], Name));
            core::Result<StyleType> Style = ReadStyle(Reader, Styles);
            if (core::Result<void> Checked = Reader.Finish(); !Checked) {
                Style = core::Fail(std::move(Checked).error());
            }
            AddStyle(Name, std::move(Style), Previous.*Map, Styles.*Map, Read.Problems);
        }
    };
    ReadSection(1, &ReadTextStyle, &UiStyles::TextStyles);
    ReadSection(2, &ReadPanelStyle, &UiStyles::PanelStyles);
    ReadSection(3, &ReadButtonStyle, &UiStyles::ButtonStyles);
    ReadSection(4, &ReadCheckboxStyle, &UiStyles::CheckboxStyles);
    ReadSection(5, &ReadSliderStyle, &UiStyles::SliderStyles);
    ReadSection(6, &ReadTextInputStyle, &UiStyles::TextInputStyles);
    ReadSection(7, &ReadScrollBarStyle, &UiStyles::ScrollBarStyles);
    return Read;
}

}  // namespace plana::ui
