#pragma once

#include <cmath>
#include <compare>

#include "plana/core/Types.h"

namespace plana::core {

// Angles carry their unit in the type (AGENTS.md rule `names`): a `Degrees` value never turns into radians or
// a plain f32 by accident. Files and tuning store degrees; trigonometry, quaternions and Jolt take radians, so
// convert with ToRadians() at that boundary and read `.Value` only there.
struct Degrees {
    f32 Value = 0.0f;

    constexpr Degrees() = default;
    constexpr explicit Degrees(f32 InValue)
        : Value(InValue) {}

    constexpr auto operator<=>(const Degrees&) const = default;
    constexpr Degrees operator-() const {
        return Degrees{-Value};
    }
    constexpr Degrees operator+(Degrees Other) const {
        return Degrees{Value + Other.Value};
    }
    constexpr Degrees operator-(Degrees Other) const {
        return Degrees{Value - Other.Value};
    }
    constexpr Degrees operator*(f32 Factor) const {
        return Degrees{Value * Factor};
    }
    constexpr Degrees operator/(f32 Divisor) const {
        return Degrees{Value / Divisor};
    }
};

struct Radians {
    f32 Value = 0.0f;

    constexpr Radians() = default;
    constexpr explicit Radians(f32 InValue)
        : Value(InValue) {}

    constexpr auto operator<=>(const Radians&) const = default;
    constexpr Radians operator-() const {
        return Radians{-Value};
    }
    constexpr Radians operator+(Radians Other) const {
        return Radians{Value + Other.Value};
    }
    constexpr Radians operator-(Radians Other) const {
        return Radians{Value - Other.Value};
    }
    constexpr Radians operator*(f32 Factor) const {
        return Radians{Value * Factor};
    }
    constexpr Radians operator/(f32 Divisor) const {
        return Radians{Value / Divisor};
    }
};

// Linear blend from A (T = 0) to B (T = 1), the same arithmetic as glm::mix.
[[nodiscard]] constexpr Degrees Lerp(Degrees A, Degrees B, f32 T) {
    return Degrees{(A.Value * (1.0f - T)) + (B.Value * T)};
}

// Same constants as glm::radians / glm::degrees, so switching to these keeps results bit-identical.
[[nodiscard]] constexpr Radians ToRadians(Degrees Angle) {
    return Radians{Angle.Value * static_cast<f32>(0.01745329251994329576923690768489)};
}

[[nodiscard]] constexpr Degrees ToDegrees(Radians Angle) {
    return Degrees{Angle.Value * static_cast<f32>(57.295779513082320876798154814105)};
}

// The same angle wrapped into [-180, 180] degrees.
[[nodiscard]] inline Degrees WrapSigned(Degrees Angle) noexcept {
    return Degrees{std::remainder(Angle.Value, 360.0f)};
}

// The same angle wrapped into [-pi, pi] radians; the f32 form is for math code that keeps radians in plain floats.
[[nodiscard]] inline f32 WrapSignedRad(f32 AngleRad) noexcept {
    return std::remainder(AngleRad, 6.28318530717958647692f);
}

[[nodiscard]] inline Radians WrapSigned(Radians Angle) noexcept {
    return Radians{WrapSignedRad(Angle.Value)};
}

}  // namespace plana::core
