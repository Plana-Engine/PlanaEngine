#pragma once

// A linear color (FieldFlags::LinearColor) as a person picks it: hue, saturation and value on the screen's scale, and
// the brightness that multiplies it past white.

#include <optional>
#include <string>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::editor {

struct PickedColor {
    // All 0 to 1; hue 0 and 1 are both red.
    f32 Hue = 0.0f;
    f32 Saturation = 0.0f;
    f32 Value = 1.0f;
    f32 Alpha = 1.0f;
    // 1 or more.
    f32 Brightness = 1.0f;

    // The color on the screen, without its brightness.
    [[nodiscard]] core::Vec3 ToScreen() const noexcept;
    [[nodiscard]] core::Vec4 ToLinear() const noexcept;
};

// Linear as picked. What the color itself does not tell (the hue of a grey, the saturation of a black) stays as it is
// in Before.
[[nodiscard]] PickedColor PickLinear(const core::Vec4& Linear, const PickedColor& Before) noexcept;

// How a swatch shows a linear color: one brighter than white keeps its hue.
[[nodiscard]] core::Vec4 ShowLinear(const core::Vec4& Linear) noexcept;

// "#ff8000", with two more digits when the color has an alpha.
[[nodiscard]] std::string ToHexText(const PickedColor& Color, bool WithAlpha);
// Color with what Text names, which may leave the '#' and the alpha out; nothing when Text is not such a color.
[[nodiscard]] std::optional<PickedColor> ReadHexText(std::string_view Typed, const PickedColor& Color);

}  // namespace plana::editor
