#pragma once

// Named looks for UI nodes, like CommonUI styles: a screen names a style (Text.Style, Panel.Style) and never holds a
// color, font or size itself, so a game restyles every screen from one file. Style files are
// engine://ui/default_styles.json, the engine's default set, then game://ui/styles.json, whose styles and colors
// replace the engine's of the same name (two file names: a game file never sits at an engine file's path):
//
//   {
//     "palette": {"text_primary": [0.95, 0.95, 0.97, 1.0], "panel_dark": [0.08, 0.09, 0.11, 0.9]},
//     "text_styles": {"body": {"font": "engine://fonts/pretendard/Pretendard-Regular.otf", "size_pixels": 32,
//                              "line_height_factor": 1.25, "color": "text_primary"}},
//     "panel_styles": {"dark": {"background_color": "panel_dark", "border_color": "accent"}},
//     "button_styles": {"primary": {"normal": {"panel": "dark", "text": "body"}, "hovered": ..., "pressed": ...,
//                                   "disabled": ..., "click_sound": "engine://audio/blip.soundcue.json"}},
//     "checkbox_styles": {"check": {"box": "box", "check": "check_mark", "box_size_pixels": 32}},
//     "slider_styles": {"bar": {"track": "track", "fill": "accent_fill", "thumb": "thumb",
//                               "track_thickness_pixels": 8, "thumb_size_pixels": [24, 24]}},
//     "text_input_styles": {"field": {"caret": "caret", "selection": "selection", "caret_width_pixels": 2}}
//   }
//
// Colors are sRGB and alpha, 0..1, and a style names them from the palette only. Changing a node's look at runtime
// means switching its style name.

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::ui {

inline constexpr std::array<std::string_view, 2> UiStyleFiles = {
    "engine://ui/default_styles.json",
    "game://ui/styles.json"
};

struct UiTextStyle {
    std::string Font = "engine://fonts/pretendard/Pretendard-Regular.otf";
    f32 SizePixels = 32.0f;
    f32 LineHeightFactor = 1.25f;
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
};

struct UiPanelStyle {
    std::optional<core::Vec4> BackgroundColor;
    std::optional<core::Vec4> BorderColor;
    std::string Image;
    core::Vec4 SlicePixels{0.0f};
    core::Vec4 ImageColor{1.0f};
};

enum class UiButtonState : u8 {
    Normal,
    Hovered,
    Pressed,
    Disabled,
};

struct UiButtonStyle {
    struct Look {
        core::StringId Panel;
        core::StringId Text;
    };

    std::array<Look, 4> States{};
    core::SoundCuePath ClickSound;

    [[nodiscard]] const Look& Get(UiButtonState State) const noexcept {
        return States[static_cast<usize>(State)];
    }
};

struct UiCheckboxStyle {
    core::StringId Box;
    core::StringId Check;
    f32 BoxSizePixels = 32.0f;
    f32 CheckInsetPixels = 6.0f;
    f32 CornerRadiusPixels = 0.0f;
    f32 BorderPixels = 0.0f;
};

struct UiSliderStyle {
    core::StringId Track;
    core::StringId Fill;
    core::StringId Thumb;
    f32 TrackThicknessPixels = 8.0f;
    core::Vec2 ThumbSizePixels{24.0f, 24.0f};
    f32 CornerRadiusPixels = 0.0f;
    f32 BorderPixels = 0.0f;
};

// The bar a scrolling Node (ScrollPosition.Bar) draws along its right edge while its content is taller than its box.
struct UiScrollBarStyle {
    core::StringId Track;
    core::StringId Thumb;
    core::StringId ThumbDragged;
    f32 WidthPixels = 8.0f;
    f32 MinThumbPixels = 24.0f;
    f32 CornerRadiusPixels = 0.0f;
};

struct UiTextInputStyle {
    core::StringId Caret;
    core::StringId Selection;
    // Text style of the Text child while it shows the placeholder (nothing typed).
    core::StringId Placeholder;
    f32 CaretWidthPixels = 2.0f;
};

struct UiStyles {
    static constexpr std::string_view ResourceName = "UiStyles";

    std::unordered_map<core::StringId, core::Vec4, core::StringIdHasher> Palette;
    std::unordered_map<core::StringId, UiTextStyle, core::StringIdHasher> TextStyles;
    std::unordered_map<core::StringId, UiPanelStyle, core::StringIdHasher> PanelStyles;
    std::unordered_map<core::StringId, UiButtonStyle, core::StringIdHasher> ButtonStyles;
    std::unordered_map<core::StringId, UiCheckboxStyle, core::StringIdHasher> CheckboxStyles;
    std::unordered_map<core::StringId, UiSliderStyle, core::StringIdHasher> SliderStyles;
    std::unordered_map<core::StringId, UiTextInputStyle, core::StringIdHasher> TextInputStyles;
    std::unordered_map<core::StringId, UiScrollBarStyle, core::StringIdHasher> ScrollBarStyles;

    [[nodiscard]] const UiTextStyle* FindText(core::StringId Name) const;
    [[nodiscard]] const UiPanelStyle* FindPanel(core::StringId Name) const;
    [[nodiscard]] const UiButtonStyle* FindButton(core::StringId Name) const;
    [[nodiscard]] const UiCheckboxStyle* FindCheckbox(core::StringId Name) const;
    [[nodiscard]] const UiSliderStyle* FindSlider(core::StringId Name) const;
    [[nodiscard]] const UiTextInputStyle* FindTextInput(core::StringId Name) const;
    [[nodiscard]] const UiScrollBarStyle* FindScrollBar(core::StringId Name) const;

    [[nodiscard]] static core::Result<UiStyles> FromJson(std::span<const core::Json> Files);
};

}  // namespace plana::ui
