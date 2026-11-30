#pragma once

#include <cmath>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "plana/core/Types.h"

namespace plana::core {

using Vec2 = glm::vec2;
using Vec3 = glm::vec3;
using Vec4 = glm::vec4;
using DVec3 = glm::dvec3;

using IVec2 = glm::ivec2;
using IVec3 = glm::ivec3;
using UVec2 = glm::uvec2;
using UVec3 = glm::uvec3;

using Mat3 = glm::mat3;
using Mat4 = glm::mat4;
using Quat = glm::quat;

// 64-bit world-space coordinate for large AAA open worlds.
// Converts to float32 only after subtracting a camera/origin anchor in float64.
struct WorldPos64 {
    f64 X = 0.0;
    f64 Y = 0.0;
    f64 Z = 0.0;

    constexpr WorldPos64() noexcept = default;
    constexpr WorldPos64(f64 InX, f64 InY, f64 InZ) noexcept
        : X(InX)
        , Y(InY)
        , Z(InZ) {}
    constexpr explicit WorldPos64(const DVec3& Vec) noexcept
        : X(Vec.x)
        , Y(Vec.y)
        , Z(Vec.z) {}

    [[nodiscard]] constexpr DVec3 ToDVec3() const noexcept {
        return DVec3{X, Y, Z};
    }

    // Camera-relative float32 coordinate for GPU rendering & local physics.
    [[nodiscard]] constexpr Vec3 ToCameraRelative(const WorldPos64& CameraOrigin) const noexcept {
        return Vec3{
            static_cast<f32>(X - CameraOrigin.X),
            static_cast<f32>(Y - CameraOrigin.Y),
            static_cast<f32>(Z - CameraOrigin.Z),
        };
    }

    [[nodiscard]] constexpr DVec3 OffsetFrom(const WorldPos64& Origin) const noexcept {
        return DVec3{X - Origin.X, Y - Origin.Y, Z - Origin.Z};
    }

    [[nodiscard]] constexpr WorldPos64 Translated(const Vec3& LocalDelta) const noexcept {
        return WorldPos64{
            X + static_cast<f64>(LocalDelta.x),
            Y + static_cast<f64>(LocalDelta.y),
            Z + static_cast<f64>(LocalDelta.z),
        };
    }

    [[nodiscard]] constexpr WorldPos64 Translated(const DVec3& WorldDelta) const noexcept {
        return WorldPos64{
            X + WorldDelta.x,
            Y + WorldDelta.y,
            Z + WorldDelta.z,
        };
    }

    [[nodiscard]] constexpr f64 DistanceSquaredTo(const WorldPos64& Other) const noexcept {
        const f64 Dx = X - Other.X;
        const f64 Dy = Y - Other.Y;
        const f64 Dz = Z - Other.Z;
        return Dx * Dx + Dy * Dy + Dz * Dz;
    }

    [[nodiscard]] f64 DistanceTo(const WorldPos64& Other) const noexcept {
        return std::sqrt(DistanceSquaredTo(Other));
    }

    constexpr bool operator==(const WorldPos64&) const noexcept = default;
};

}  // namespace plana::core
