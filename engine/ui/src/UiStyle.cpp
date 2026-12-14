#include "plana/ui/UiStyle.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Reflection.h"

namespace plana::ui {

namespace {

constexpr std::array<std::string_view, 4> Sections = {"palette", "text_styles", "panel_styles", "button_styles"};

// Each section of every file, merged by name: a later file's entry replaces an earlier one's.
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
                    std::format("unknown key '{}' (known: palette, text_styles, panel_styles, button_styles)", Key)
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

// Reads the palette color named by Key into Out; an unknown color name is an error.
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
            if (const std::string Problem = core::CheckAssetPathForm(core::AssetPathKind::SoundCue, ClickSound);
                !Problem.empty()) {
                Reader.Fail("click_sound", Problem);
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

core::Result<UiStyles> UiStyles::FromJson(std::span<const core::Json> Files) {
    core::Result<std::array<core::Json, Sections.size()>> Merged = MergeFiles(Files);
    if (!Merged) {
        return core::Fail(std::move(Merged).error());
    }
    UiStyles Styles;
    // Colors first, then what names them: text and panel styles, then buttons, which name those.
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
    return Styles;
}

}  // namespace plana::ui
