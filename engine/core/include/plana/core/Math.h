#pragma once

#include <algorithm>
#include <cmath>
// glm is installed under plana/core/detail (cmake/vcpkg-overlays/ports/glm), so this header is the only way in.
#include <plana/core/detail/glm/glm.hpp>
#include <plana/core/detail/glm/gtc/constants.hpp>
#include <plana/core/detail/glm/gtc/matrix_transform.hpp>
#include <plana/core/detail/glm/gtc/packing.hpp>
#include <plana/core/detail/glm/gtc/quaternion.hpp>

#include "plana/core/Angle.h"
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
struct WorldPosition64 {
    f64 X = 0.0;
    f64 Y = 0.0;
    f64 Z = 0.0;

    constexpr WorldPosition64() noexcept = default;
    constexpr WorldPosition64(f64 InX, f64 InY, f64 InZ) noexcept
        : X(InX)
        , Y(InY)
        , Z(InZ) {}
    constexpr explicit WorldPosition64(const DVec3& Vector) noexcept
        : X(Vector.x)
        , Y(Vector.y)
        , Z(Vector.z) {}

    [[nodiscard]] constexpr DVec3 ToDVec3() const noexcept {
        return DVec3{X, Y, Z};
    }

    // Camera-relative float32 coordinate for GPU rendering & local physics.
    [[nodiscard]] constexpr Vec3 ToCameraRelative(const WorldPosition64& CameraOrigin) const noexcept {
        return Vec3{
            static_cast<f32>(X - CameraOrigin.X),
            static_cast<f32>(Y - CameraOrigin.Y),
            static_cast<f32>(Z - CameraOrigin.Z),
        };
    }

    [[nodiscard]] constexpr DVec3 OffsetFrom(const WorldPosition64& Origin) const noexcept {
        return DVec3{X - Origin.X, Y - Origin.Y, Z - Origin.Z};
    }

    [[nodiscard]] constexpr WorldPosition64 Translated(const Vec3& LocalDelta) const noexcept {
        return WorldPosition64{
            X + static_cast<f64>(LocalDelta.x),
            Y + static_cast<f64>(LocalDelta.y),
            Z + static_cast<f64>(LocalDelta.z),
        };
    }

    [[nodiscard]] constexpr WorldPosition64 Translated(const DVec3& WorldDelta) const noexcept {
        return WorldPosition64{
            X + WorldDelta.x,
            Y + WorldDelta.y,
            Z + WorldDelta.z,
        };
    }

    [[nodiscard]] constexpr f64 DistanceSquaredTo(const WorldPosition64& Other) const noexcept {
        const f64 Dx = X - Other.X;
        const f64 Dy = Y - Other.Y;
        const f64 Dz = Z - Other.Z;
        return Dx * Dx + Dy * Dy + Dz * Dz;
    }

    [[nodiscard]] f64 DistanceTo(const WorldPosition64& Other) const noexcept {
        return std::sqrt(DistanceSquaredTo(Other));
    }

    constexpr bool operator==(const WorldPosition64&) const noexcept = default;
};

// True when every component is a finite number (no NaN or infinity).
[[nodiscard]] inline bool IsFiniteVec3(const Vec3& Vector) noexcept {
    return std::isfinite(Vector.x) && std::isfinite(Vector.y) && std::isfinite(Vector.z);
}

// The engine's axes (AGENTS.md rule `axis-convention`, Bevy and Godot convention): right-handed, +Y up, meters. Every
// entity (cameras, lights, characters) and every cooked model faces Axis::Forward (-Z) with Axis::Right (+X) as its
// right. Write directions with these names, never as hand-written axis vectors.
struct Axis {
    static constexpr Vec3 Forward{0.0f, 0.0f, -1.0f};
    static constexpr Vec3 Right{1.0f, 0.0f, 0.0f};
    static constexpr Vec3 Up{0.0f, 1.0f, 0.0f};
};

// Yaw convention of the whole engine (characters, cameras, animation): a rotation about Axis::Up. Yaw 0 faces
// Axis::Forward (-Z) and a positive yaw turns toward the left (-X), counterclockwise seen from above. Build directions
// from a yaw with these, not by hand.
[[nodiscard]] inline Vec3 YawForward(f32 YawRad) noexcept {
    return Vec3{-std::sin(YawRad), 0.0f, -std::cos(YawRad)};
}

[[nodiscard]] inline Vec3 YawRight(f32 YawRad) noexcept {
    return Vec3{std::cos(YawRad), 0.0f, -std::sin(YawRad)};
}

// Unit view direction for a yaw and a pitch (positive pitch looks down).
[[nodiscard]] inline Vec3 YawPitchForward(f32 YawRad, f32 PitchRad) noexcept {
    return Vec3{-std::sin(YawRad) * std::cos(PitchRad), -std::sin(PitchRad), -std::cos(YawRad) * std::cos(PitchRad)};
}

// Yaw of a direction's horizontal part, the inverse of YawForward (0 for a straight up or down direction).
[[nodiscard]] inline f32 YawOf(const Vec3& Direction) noexcept {
    return std::atan2(0.0f - Direction.x, 0.0f - Direction.z);
}

// The same two for code that works in the ground plane with [x, z] vectors.
[[nodiscard]] inline Vec2 YawForwardXz(f32 YawRad) noexcept {
    return Vec2{-std::sin(YawRad), -std::cos(YawRad)};
}

[[nodiscard]] inline f32 YawOfXz(const Vec2& DirectionXz) noexcept {
    return std::atan2(0.0f - DirectionXz.x, 0.0f - DirectionXz.y);
}

// Unit vector along Direction, or Fallback for a zero-length / non-finite input.
[[nodiscard]] inline Vec3 SafeNormalize(const Vec3& Direction, const Vec3& Fallback) noexcept {
    const f32 LengthSquared = glm::dot(Direction, Direction);
    if (!std::isfinite(LengthSquared) || LengthSquared <= 1e-12f) {
        return Fallback;
    }
    return Direction / std::sqrt(LengthSquared);
}

// Unit quaternion, or identity for a zero-length / non-finite input.
[[nodiscard]] inline Quat SafeNormalizeQuat(const Quat& Rotation) noexcept {
    if (!std::isfinite(Rotation.w) || !std::isfinite(Rotation.x) || !std::isfinite(Rotation.y) ||
        !std::isfinite(Rotation.z)) {
        return Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const f32 LengthSquared = glm::dot(Rotation, Rotation);
    if (!std::isfinite(LengthSquared) || LengthSquared <= 1e-8f) {
        return Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    return Rotation / std::sqrt(LengthSquared);
}

// Slerp along the shorter arc (B is negated when A and B lie in opposite hemispheres). Alpha is clamped to [0, 1].
// A and B are expected to be unit quaternions; pass them through SafeNormalizeQuat first when they may not be.
[[nodiscard]] inline Quat SlerpShortest(const Quat& A, const Quat& B, f32 Alpha) noexcept {
    const f32 Clamped = std::clamp(Alpha, 0.0f, 1.0f);
    const Quat SafeB = (glm::dot(A, B) < 0.0f) ? -B : B;
    return glm::normalize(glm::slerp(A, SafeB, Clamped));
}

// The rotation that turns Axis::Forward to Forward (normalized here) and keeps Axis::Up as close to up as it can, like
// a camera looking along Forward without roll. Straight up or down, Axis::Forward takes the place of up. Identity for
// a zero-length Forward.
[[nodiscard]] inline Quat RotationFacing(const Vec3& Forward) noexcept {
    const f32 LengthSquared = glm::dot(Forward, Forward);
    if (!std::isfinite(LengthSquared) || LengthSquared <= 1e-12f) {
        return Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const Vec3 Back = -Forward / std::sqrt(LengthSquared);
    const Vec3 UpHint = std::abs(Back.y) > 0.9999f ? Axis::Forward : Axis::Up;
    const Vec3 Right = glm::normalize(glm::cross(UpHint, Back));
    const Vec3 Up = glm::cross(Back, Right);
    return glm::normalize(glm::quat_cast(Mat3{Right, Up, Back}));
}

// Rotation part of an affine matrix: columns divided by their scale, a mirrored basis flipped back to a proper
// rotation (X axis negated). Identity when any axis has (near) zero scale.
[[nodiscard]] inline Quat ExtractRotation(const Mat4& Matrix) noexcept {
    const Vec3 Column0{Matrix[0]};
    const Vec3 Column1{Matrix[1]};
    const Vec3 Column2{Matrix[2]};
    const f32 Sx = glm::length(Column0);
    const f32 Sy = glm::length(Column1);
    const f32 Sz = glm::length(Column2);
    if (Sx <= 1e-6f || Sy <= 1e-6f || Sz <= 1e-6f) {
        return Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    Mat3 Rotation{Column0 / Sx, Column1 / Sy, Column2 / Sz};
    if (glm::determinant(Rotation) < 0.0f) {
        Rotation[0] = -Rotation[0];
    }
    return glm::normalize(glm::quat_cast(Rotation));
}

}  // namespace plana::core
