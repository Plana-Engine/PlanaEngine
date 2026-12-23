#include "ColorModel.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <system_error>

namespace plana::editor {

namespace {

[[nodiscard]] f32 LinearToScreen(f32 Linear) noexcept {
    return Linear <= 0.0031308f ? Linear * 12.92f : (1.055f * std::pow(Linear, 1.0f / 2.4f)) - 0.055f;
}

[[nodiscard]] f32 ScreenToLinear(f32 Shown) noexcept {
    return Shown <= 0.04045f ? Shown / 12.92f : std::pow((Shown + 0.055f) / 1.055f, 2.4f);
}

[[nodiscard]] f32 LargestChannel(const core::Vec3& Color) noexcept {
    return std::max({Color.r, Color.g, Color.b});
}

[[nodiscard]] PickedColor PickScreen(const core::Vec3& Shown, const PickedColor& Before) noexcept {
    PickedColor Picked = Before;
    Picked.Value = LargestChannel(Shown);
    if (Picked.Value <= 0.0f) {
        return Picked;
    }
    const f32 Spread = Picked.Value - std::min({Shown.r, Shown.g, Shown.b});
    Picked.Saturation = Spread / Picked.Value;
    if (Spread <= 0.0f) {
        return Picked;
    }
    f32 Sixths = 0.0f;
    if (Picked.Value == Shown.r) {
        Sixths = (Shown.g - Shown.b) / Spread;
    } else if (Picked.Value == Shown.g) {
        Sixths = 2.0f + ((Shown.b - Shown.r) / Spread);
    } else {
        Sixths = 4.0f + ((Shown.r - Shown.g) / Spread);
    }
    Picked.Hue = Sixths < 0.0f ? (Sixths + 6.0f) / 6.0f : Sixths / 6.0f;
    return Picked;
}

}  // namespace

core::Vec3 PickedColor::ToScreen() const noexcept {
    const auto Channel = [this](f32 Turn) {
        const f32 Sixths = std::fmod((Hue * 6.0f) + Turn, 6.0f);
        const f32 Pure = std::clamp(std::abs(Sixths - 3.0f) - 1.0f, 0.0f, 1.0f);
        return Value * (1.0f - (Saturation * (1.0f - Pure)));
    };
    return {Channel(0.0f), Channel(4.0f), Channel(2.0f)};
}

core::Vec4 PickedColor::ToLinear() const noexcept {
    const core::Vec3 Shown = ToScreen();
    return {
        ScreenToLinear(Shown.r) * Brightness,
        ScreenToLinear(Shown.g) * Brightness,
        ScreenToLinear(Shown.b) * Brightness,
        Alpha,
    };
}

PickedColor PickLinear(const core::Vec4& Linear, const PickedColor& Before) noexcept {
    // The rounding of a written value must not move what the person picked.
    const core::Vec4 Off = glm::abs(Before.ToLinear() - Linear);
    const f32 Brightness = std::max(LargestChannel(core::Vec3(Linear)), 1.0f);
    if (std::max(LargestChannel(core::Vec3(Off)), Off.a) <= 0.0002f * Brightness) {
        return Before;
    }
    const core::Vec4 Shown = ShowLinear(Linear);
    PickedColor Picked = PickScreen(core::Vec3(Shown), Before);
    Picked.Alpha = Linear.a;
    Picked.Brightness = Brightness;
    return Picked;
}

core::Vec4 ShowLinear(const core::Vec4& Linear) noexcept {
    const f32 Brightness = std::max(LargestChannel(core::Vec3(Linear)), 1.0f);
    const auto Channel = [Brightness](f32 Value) {
        return LinearToScreen(std::max(Value, 0.0f) / Brightness);
    };
    return {Channel(Linear.r), Channel(Linear.g), Channel(Linear.b), std::clamp(Linear.a, 0.0f, 1.0f)};
}

std::string ToHexText(const PickedColor& Color, bool WithAlpha) {
    const auto Byte = [](f32 Channel) {
        return static_cast<u32>(std::lround(std::clamp(Channel, 0.0f, 1.0f) * 255.0f));
    };
    const core::Vec3 Shown = Color.ToScreen();
    std::string Text = std::format("#{:02x}{:02x}{:02x}", Byte(Shown.r), Byte(Shown.g), Byte(Shown.b));
    if (WithAlpha) {
        Text += std::format("{:02x}", Byte(Color.Alpha));
    }
    return Text;
}

std::optional<PickedColor> ReadHexText(std::string_view Text, const PickedColor& Color) {
    if (Text.starts_with('#')) {
        Text.remove_prefix(1);
    }
    u32 Digits = 0;
    const auto [End, Error] = std::from_chars(Text.data(), Text.data() + Text.size(), Digits, 16);
    if (Error != std::errc{} || End != Text.data() + Text.size() || (Text.size() != 6u && Text.size() != 8u)) {
        return std::nullopt;
    }
    const bool WithAlpha = Text.size() == 8u;
    const u32 Rgba = WithAlpha ? Digits : (Digits << 8u) | 0xFFu;
    const auto Channel = [Rgba](u32 Shift) {
        return static_cast<f32>((Rgba >> Shift) & 0xFFu) / 255.0f;
    };
    PickedColor Picked = PickScreen({Channel(24u), Channel(16u), Channel(8u)}, Color);
    if (WithAlpha) {
        Picked.Alpha = Channel(0u);
    }
    return Picked;
}

}  // namespace plana::editor
