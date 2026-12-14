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
//                               "track_thickness_pixels": 8, "thumb_size_pixels": [24, 24]}}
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

// The style files, read in this order; a later file's palette colors and styles replace an earlier one's of the same
// name. The engine's must exist, the game's may not.
inline constexpr std::array<std::string_view, 2> UiStyleFiles = {
    "engine://ui/default_styles.json",
    "game://ui/styles.json"
};

// The look of a Text's glyphs.
struct UiTextStyle {
    // A font file (OpenType or TrueType) under engine:// or game://. Glyphs it lacks come from the engine's default
    // font.
    std::string Font = "engine://fonts/pretendard/Pretendard-Regular.otf";
    // Em size in reference pixels (UiScale applies).
    f32 SizePixels = 32.0f;
    // Distance between baselines, in ems.
    f32 LineHeightFactor = 1.25f;
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
};

// The look of a Node's box: its fill and its border (widths: Node.Border). Either may be left out.
struct UiPanelStyle {
    std::optional<core::Vec4> BackgroundColor;
    std::optional<core::Vec4> BorderColor;
    // An image drawn over the fill as a 9-slice (a cooked texture key; empty draws none): corners SlicePixels wide
    // (left, top, right, bottom, in image pixels, scaled with the UI) keep their size, edges and middle stretch. Zero
    // slices stretch the whole image. Tinted by ImageColor.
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

// The panel and text style a button shows in each state.
struct UiButtonStyle {
    struct Look {
        core::StringId Panel;
        core::StringId Text;
    };

    // By UiButtonState.
    std::array<Look, 4> States{};
    // Played in 2D when the Button is clicked or confirmed ("click_sound", optional).
    core::SoundCuePath ClickSound;

    [[nodiscard]] const Look& Get(UiButtonState State) const noexcept {
        return States[static_cast<usize>(State)];
    }
};

// How a Checkbox draws its box and check mark; the Button's style draws the rest of the Node. Box and check are panel
// styles: their background color, border color (BorderPixels wide) and image.
struct UiCheckboxStyle {
    core::StringId Box;
    // Drawn inside the box, CheckInsetPixels in from its edges, while the Checkbox is checked.
    core::StringId Check;
    // Reference pixels (UiScale applies), like every size here.
    f32 BoxSizePixels = 32.0f;
    f32 CheckInsetPixels = 6.0f;
    f32 CornerRadiusPixels = 0.0f;
    f32 BorderPixels = 0.0f;
};

// How a Slider draws its track, its fill (from Min up to the value) and its thumb (at the value); the Button's style
// draws the Node behind them. Each part is a panel style: its background color, border color (BorderPixels wide) and
// image.
struct UiSliderStyle {
    core::StringId Track;
    core::StringId Fill;
    core::StringId Thumb;
    // Reference pixels (UiScale applies), like every size here.
    f32 TrackThicknessPixels = 8.0f;
    core::Vec2 ThumbSizePixels{24.0f, 24.0f};
    // Of every part; a radius of half a part's height draws it round-ended.
    f32 CornerRadiusPixels = 0.0f;
    f32 BorderPixels = 0.0f;
};

// Every style the UI can show, by name (UiWorld::LoadStyles).
struct UiStyles {
    static constexpr std::string_view ResourceName = "UiStyles";

    std::unordered_map<core::StringId, core::Vec4, core::StringIdHasher> Palette;
    std::unordered_map<core::StringId, UiTextStyle, core::StringIdHasher> TextStyles;
    std::unordered_map<core::StringId, UiPanelStyle, core::StringIdHasher> PanelStyles;
    std::unordered_map<core::StringId, UiButtonStyle, core::StringIdHasher> ButtonStyles;
    std::unordered_map<core::StringId, UiCheckboxStyle, core::StringIdHasher> CheckboxStyles;
    std::unordered_map<core::StringId, UiSliderStyle, core::StringIdHasher> SliderStyles;

    [[nodiscard]] const UiTextStyle* FindText(core::StringId Name) const;
    [[nodiscard]] const UiPanelStyle* FindPanel(core::StringId Name) const;
    [[nodiscard]] const UiButtonStyle* FindButton(core::StringId Name) const;
    [[nodiscard]] const UiCheckboxStyle* FindCheckbox(core::StringId Name) const;
    [[nodiscard]] const UiSliderStyle* FindSlider(core::StringId Name) const;

    // Reads style files (UiStyleFiles order). Unknown keys, a color not in the palette and a button, checkbox or slider
    // naming a panel or text style that does not exist are errors.
    [[nodiscard]] static core::Result<UiStyles> FromJson(std::span<const core::Json> Files);
};

}  // namespace plana::ui
