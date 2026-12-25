#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "plana/core/Types.h"

namespace plana::core {

[[nodiscard]] inline f32 SrgbToLinear(f32 Encoded) noexcept {
    return Encoded <= 0.04045f ? Encoded / 12.92f : std::pow((Encoded + 0.055f) / 1.055f, 2.4f);
}

[[nodiscard]] inline f32 LinearToSrgb(f32 Linear) noexcept {
    return Linear <= 0.0031308f ? Linear * 12.92f : 1.055f * std::pow(Linear, 1.0f / 2.4f) - 0.055f;
}

[[nodiscard]] inline f32 SrgbByteToLinear(u8 Encoded) noexcept {
    static const std::array<f32, 256> LinearValues = [] {
        std::array<f32, 256> Values{};
        for (usize Byte = 0; Byte < Values.size(); ++Byte) {
            Values[Byte] = SrgbToLinear(static_cast<f32>(Byte) / 255.0f);
        }
        return Values;
    }();
    return LinearValues[Encoded];
}

[[nodiscard]] inline u8 LinearToSrgbByte(f32 Linear) noexcept {
    return static_cast<u8>(std::lround(LinearToSrgb(std::clamp(Linear, 0.0f, 1.0f)) * 255.0f));
}

}  // namespace plana::core
