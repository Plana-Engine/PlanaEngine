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

core::Result<std::array<core::Json, Sections.size()>> MergeFiles(std::span<const core::Json> Files) {
    std::array<core::Json, Sections.size()> Merged;
    for (core::Json& Section : Merged) {
        Section = core::Json::MakeObject();
    }
    for (const core::Json& File : Files) {
        if (!File.IsObject()) {
            return core::Fail(core::ErrorCode::InvalidData, "a style file is one JSON object");
        }
        for (const auto& [Key, Value] : File.Members()) {
            const auto Found = std::ranges::find(Sections, Key);
            if (Found == Sections.end()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "unknown key '{}' (known: palette, text_styles, panel_styles, button_styles, "
                        "checkbox_styles, slider_styles, text_input_styles, scroll_bar_styles)",
                        Key
                    )
                );
            }
            if (!Value.IsObject()) {
                return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is an object of names", Key));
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
    const auto Found = Styles.Palette.find(core::StringId::FromText(Name));
    if (Found == Styles.Palette.end()) {
        Reader.Fail(Key, std::format("'{}' is not a palette color", Name));
        return;
    }
    Out = Found->second;
}

core::Result<void> ReadPalette(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        const core::Json Wrapped = core::Json{{"color", Value}};
        core::JsonObjectReader Reader(Wrapped, std::format("palette.{}", Name));
        core::Vec4 Color{};
        Reader.ReadRequired("color", Color);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("palette '{}': a color is [r, g, b, a]", Name));
        }
        Styles.Palette.insert_or_assign(core::StringId::FromText(Name), Color);
    }
    return {};
}

core::Result<void> ReadTextStyles(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        core::JsonObjectReader Reader(Value, std::format("text_styles.{}", Name));
        UiTextStyle Style;
        Reader.Read("font", Style.Font);
        Reader.Read("size_pixels", Style.SizePixels);
        Reader.Read("line_height_factor", Style.LineHeightFactor);
        std::optional<core::Vec4> Color;
        if (!Reader.Has("color")) {
            Reader.Fail("color", "is required");
        }
        ReadColor(Reader, "color", Styles, Color);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (Style.SizePixels <= 0.0f || Style.LineHeightFactor <= 0.0f) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("text_styles.{}: size_pixels and line_height_factor must be above 0", Name)
            );
        }
        Style.Color = Color.value_or(Style.Color);
        Styles.TextStyles.insert_or_assign(core::StringId::FromText(Name), std::move(Style));
    }
    return {};
}

core::Result<void> ReadPanelStyles(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        core::JsonObjectReader Reader(Value, std::format("panel_styles.{}", Name));
        UiPanelStyle Style;
        ReadColor(Reader, "background_color", Styles, Style.BackgroundColor);
        ReadColor(Reader, "border_color", Styles, Style.BorderColor);
        Reader.Read("image", Style.Image);
        Reader.Read("slice_pixels", Style.SlicePixels);
        std::optional<core::Vec4> ImageColor;
        ReadColor(Reader, "image_color", Styles, ImageColor);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (Style.SlicePixels.x < 0.0f || Style.SlicePixels.y < 0.0f || Style.SlicePixels.z < 0.0f ||
            Style.SlicePixels.w < 0.0f) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("panel_styles.{}: slice_pixels are [left, top, right, bottom], none below 0", Name)
            );
        }
        if (Style.Image.empty() && (Reader.Has("slice_pixels") || ImageColor.has_value())) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("panel_styles.{}: slice_pixels and image_color go with an image", Name)
            );
        }
        Style.ImageColor = ImageColor.value_or(Style.ImageColor);
        Styles.PanelStyles.insert_or_assign(core::StringId::FromText(Name), Style);
    }
    return {};
}

core::Result<void> ReadButtonStyles(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        core::JsonObjectReader Reader(Value, std::format("button_styles.{}", Name));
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
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        Styles.ButtonStyles.insert_or_assign(core::StringId::FromText(Name), Style);
    }
    return {};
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

core::Result<void> CheckSizes(std::string_view Where, std::initializer_list<f32> Sizes) {
    if (std::ranges::any_of(Sizes, [](f32 Size) {
            return !(Size >= 0.0f);
        })) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: sizes in pixels are 0 or more", Where));
    }
    return {};
}

core::Result<void> ReadCheckboxStyles(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        const std::string Where = std::format("checkbox_styles.{}", Name);
        core::JsonObjectReader Reader(Value, Where);
        UiCheckboxStyle Style;
        ReadPanelName(Reader, "box", Styles, Style.Box);
        ReadPanelName(Reader, "check", Styles, Style.Check);
        Reader.Read("box_size_pixels", Style.BoxSizePixels);
        Reader.Read("check_inset_pixels", Style.CheckInsetPixels);
        Reader.Read("corner_radius_pixels", Style.CornerRadiusPixels);
        Reader.Read("border_pixels", Style.BorderPixels);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (core::Result<void> Sizes = CheckSizes(
                Where,
                {Style.BoxSizePixels, Style.CheckInsetPixels, Style.CornerRadiusPixels, Style.BorderPixels}
            );
            !Sizes) {
            return Sizes;
        }
        Styles.CheckboxStyles.insert_or_assign(core::StringId::FromText(Name), Style);
    }
    return {};
}

core::Result<void> ReadSliderStyles(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        const std::string Where = std::format("slider_styles.{}", Name);
        core::JsonObjectReader Reader(Value, Where);
        UiSliderStyle Style;
        ReadPanelName(Reader, "track", Styles, Style.Track);
        ReadPanelName(Reader, "fill", Styles, Style.Fill);
        ReadPanelName(Reader, "thumb", Styles, Style.Thumb);
        Reader.Read("track_thickness_pixels", Style.TrackThicknessPixels);
        Reader.Read("thumb_size_pixels", Style.ThumbSizePixels);
        Reader.Read("corner_radius_pixels", Style.CornerRadiusPixels);
        Reader.Read("border_pixels", Style.BorderPixels);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (core::Result<void> Sizes = CheckSizes(
                Where,
                {Style.TrackThicknessPixels,
                 Style.ThumbSizePixels.x,
                 Style.ThumbSizePixels.y,
                 Style.CornerRadiusPixels,
                 Style.BorderPixels}
            );
            !Sizes) {
            return Sizes;
        }
        Styles.SliderStyles.insert_or_assign(core::StringId::FromText(Name), Style);
    }
    return {};
}

core::Result<void> ReadTextInputStyles(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        const std::string Where = std::format("text_input_styles.{}", Name);
        core::JsonObjectReader Reader(Value, Where);
        UiTextInputStyle Style;
        ReadPanelName(Reader, "caret", Styles, Style.Caret);
        ReadPanelName(Reader, "selection", Styles, Style.Selection);
        std::string Placeholder;
        Reader.ReadRequired("placeholder", Placeholder);
        Style.Placeholder = core::StringId::FromText(Placeholder);
        if (!Reader.HasError() && Styles.FindText(Style.Placeholder) == nullptr) {
            Reader.Fail("placeholder", std::format("'{}' is not a text style", Placeholder));
        }
        Reader.Read("caret_width_pixels", Style.CaretWidthPixels);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (core::Result<void> Sizes = CheckSizes(Where, {Style.CaretWidthPixels}); !Sizes) {
            return Sizes;
        }
        Styles.TextInputStyles.insert_or_assign(core::StringId::FromText(Name), Style);
    }
    return {};
}

core::Result<void> ReadScrollBarStyles(const core::Json& Section, UiStyles& Styles) {
    for (const auto& [Name, Value] : Section.Members()) {
        const std::string Where = std::format("scroll_bar_styles.{}", Name);
        core::JsonObjectReader Reader(Value, Where);
        UiScrollBarStyle Style;
        ReadPanelName(Reader, "track", Styles, Style.Track);
        ReadPanelName(Reader, "thumb", Styles, Style.Thumb);
        ReadPanelName(Reader, "thumb_dragged", Styles, Style.ThumbDragged);
        Reader.Read("width_pixels", Style.WidthPixels);
        Reader.Read("min_thumb_pixels", Style.MinThumbPixels);
        Reader.Read("corner_radius_pixels", Style.CornerRadiusPixels);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (core::Result<void> Sizes =
                CheckSizes(Where, {Style.WidthPixels, Style.MinThumbPixels, Style.CornerRadiusPixels});
            !Sizes) {
            return Sizes;
        }
        Styles.ScrollBarStyles.insert_or_assign(core::StringId::FromText(Name), Style);
    }
    return {};
}

template <typename StyleType>
const StyleType* FindStyle(
    const std::unordered_map<core::StringId, StyleType, core::StringIdHasher>& Map,
    core::StringId Name
) {
    const auto Found = Map.find(Name);
    return Found != Map.end() ? &Found->second : nullptr;
}

}  // namespace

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

core::Result<UiStyles> UiStyles::FromJson(std::span<const core::Json> Files) {
    core::Result<std::array<core::Json, Sections.size()>> Merged = MergeFiles(Files);
    if (!Merged) {
        return core::Fail(std::move(Merged).error());
    }
    UiStyles Styles;
    if (core::Result<void> Read = ReadPalette((*Merged)[0], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Read = ReadTextStyles((*Merged)[1], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Read = ReadPanelStyles((*Merged)[2], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Read = ReadButtonStyles((*Merged)[3], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Read = ReadCheckboxStyles((*Merged)[4], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Read = ReadSliderStyles((*Merged)[5], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Read = ReadTextInputStyles((*Merged)[6], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Read = ReadScrollBarStyles((*Merged)[7], Styles); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Styles;
}

}  // namespace plana::ui
