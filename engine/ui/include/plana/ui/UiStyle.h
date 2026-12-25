#pragma once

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
inline constexpr std::array<std::string_view, 2> EditorUiStyleFiles = {
    "engine://ui/default_styles.json",
    "engine://editor/ui/styles.json"
};

// The letters' distance fields reach no further than this share of the text size.
inline constexpr f32 MaxOutlinePerSize = 1.0f / 7.0f;

inline constexpr std::string_view DefaultUiFont = "engine://fonts/pretendard/Pretendard-SemiBold.otf";

struct UiTextStyle {
    std::string Font{DefaultUiFont};
    f32 SizePixels = 32.0f;
    f32 LineHeightFactor = 1.25f;
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 OutlineColor{0.0f, 0.0f, 0.0f, 1.0f};
    f32 OutlinePixels = 0.0f;
};

struct UiPanelStyle {
    std::optional<core::Vec4> BackgroundColor;
    // Where set, the background blends to this color along BackgroundDirection (x right, y down).
    std::optional<core::Vec4> BackgroundEndColor;
    core::Vec2 BackgroundDirection{0.0f, 1.0f};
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
    core::StringId Placeholder;
    f32 CaretWidthPixels = 2.0f;
};

struct UiStylesRead;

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

    [[nodiscard]] const core::Vec4* FindColor(core::StringId Name) const;
    [[nodiscard]] const UiTextStyle* FindText(core::StringId Name) const;
    [[nodiscard]] const UiPanelStyle* FindPanel(core::StringId Name) const;
    [[nodiscard]] const UiButtonStyle* FindButton(core::StringId Name) const;
    [[nodiscard]] const UiCheckboxStyle* FindCheckbox(core::StringId Name) const;
    [[nodiscard]] const UiSliderStyle* FindSlider(core::StringId Name) const;
    [[nodiscard]] const UiTextInputStyle* FindTextInput(core::StringId Name) const;
    [[nodiscard]] const UiScrollBarStyle* FindScrollBar(core::StringId Name) const;

    [[nodiscard]] static UiStylesRead FromJson(std::span<const core::Json> Files, const UiStyles& Previous);
};

struct UiStylesRead {
    UiStyles Styles;
    std::vector<core::Error> Problems;
};

}  // namespace plana::ui
