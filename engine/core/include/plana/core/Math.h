#pragma once

#include <algorithm>
#include <cmath>
#include <plana/core/detail/glm/glm.hpp>
#include <plana/core/detail/glm/gtc/constants.hpp>
#include <plana/core/detail/glm/gtc/matrix_transform.hpp>
#include <plana/core/detail/glm/gtc/packing.hpp>
#include <plana/core/detail/glm/gtc/quaternion.hpp>
#include <type_traits>

#include "plana/core/Angle.h"
#include "plana/core/Types.h"

namespace plana::core {

using Vec2 = glm::vec2;
using Vec3 = glm::vec3;
using Vec4 = glm::vec4;
using DVec2 = glm::dvec2;
using DVec3 = glm::dvec3;
static_assert(!std::is_convertible_v<Vec2, DVec2> && !std::is_convertible_v<DVec3, Vec3>);

using IVec2 = glm::ivec2;
using UVec2 = glm::uvec2;
using UVec3 = glm::uvec3;
using UVec4 = glm::uvec4;

using Mat3 = glm::mat3;
using Mat4 = glm::mat4;
using Quat = glm::quat;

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

[[nodiscard]] inline bool IsFiniteVec3(const Vec3& Vector) noexcept {
    return std::isfinite(Vector.x) && std::isfinite(Vector.y) && std::isfinite(Vector.z);
}

struct Axis {
    static constexpr Vec3 Forward{0.0f, 0.0f, -1.0f};
    static constexpr Vec3 Right{1.0f, 0.0f, 0.0f};
    static constexpr Vec3 Up{0.0f, 1.0f, 0.0f};
};

inline constexpr Vec3 FlatTangentSpaceNormal{0.0f, 0.0f, 1.0f};

// How much of the way to its target a value goes in one step; the same speed at every step length.
[[nodiscard]] inline f32 SmoothingBlend(f32 RatePerSec, f32 DeltaSec) noexcept {
    return 1.0f - std::exp(-RatePerSec * DeltaSec);
}

[[nodiscard]] inline f32 MoveToward(f32 Value, f32 Target, f32 Step) noexcept {
    return Value < Target ? std::min(Value + Step, Target) : std::max(Value - Step, Target);
}

[[nodiscard]] inline Vec3 YawForward(f32 YawRad) noexcept {
    return Vec3{-std::sin(YawRad), 0.0f, -std::cos(YawRad)};
}

[[nodiscard]] inline Vec3 YawRight(f32 YawRad) noexcept {
    return Vec3{std::cos(YawRad), 0.0f, -std::sin(YawRad)};
}

[[nodiscard]] inline Vec3 YawPitchForward(f32 YawRad, f32 PitchRad) noexcept {
    return Vec3{-std::sin(YawRad) * std::cos(PitchRad), std::sin(PitchRad), -std::cos(YawRad) * std::cos(PitchRad)};
}

[[nodiscard]] inline f32 YawRadOf(const Vec3& Direction) noexcept {
    return std::atan2(0.0f - Direction.x, 0.0f - Direction.z);
}

[[nodiscard]] inline Vec2 YawForwardXz(f32 YawRad) noexcept {
    return Vec2{-std::sin(YawRad), -std::cos(YawRad)};
}

[[nodiscard]] inline f32 YawRadOfXz(const Vec2& DirectionXz) noexcept {
    return std::atan2(0.0f - DirectionXz.x, 0.0f - DirectionXz.y);
}

[[nodiscard]] inline Vec3 SafeNormalize(const Vec3& Direction, const Vec3& Fallback) noexcept {
    const f32 LengthSquared = glm::dot(Direction, Direction);
    if (!std::isfinite(LengthSquared) || LengthSquared <= 1e-12f) {
        return Fallback;
    }
    return Direction / std::sqrt(LengthSquared);
}

// Identity for a zero rotation; a NaN stays a NaN.
[[nodiscard]] inline Quat NormalizeOrIdentity(const Quat& Rotation) noexcept {
    const f32 LengthSquared = glm::dot(Rotation, Rotation);
    return LengthSquared <= 1e-8f ? Quat{1.0f, 0.0f, 0.0f, 0.0f} : Rotation / std::sqrt(LengthSquared);
}

[[nodiscard]] inline Quat SafeNormalizeQuat(const Quat& Rotation) noexcept {
    return std::isfinite(glm::dot(Rotation, Rotation)) ? NormalizeOrIdentity(Rotation) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
}

// Where a line crosses the plane of a triangle: Origin + Direction * Along, which is A + (B - A) * U + (C - A) * V.
struct TrianglePlaneHit {
    f32 Along = 0.0f;
    f32 U = 0.0f;
    f32 V = 0.0f;
    // Positive where the line meets the counterclockwise side.
    f32 Determinant = 0.0f;

    [[nodiscard]] bool IsInside() const noexcept {
        return Determinant != 0.0f && U >= 0.0f && V >= 0.0f && U + V <= 1.0f;
    }
};

// Moller-Trumbore.
[[nodiscard]] inline TrianglePlaneHit CrossTriangle(
    const Vec3& Origin,
    const Vec3& Direction,
    const Vec3& A,
    const Vec3& B,
    const Vec3& C
) noexcept {
    const Vec3 Edge1 = B - A;
    const Vec3 Edge2 = C - A;
    const Vec3 P = glm::cross(Direction, Edge2);
    const f32 Determinant = glm::dot(Edge1, P);
    if (Determinant == 0.0f) {
        return {};
    }
    const Vec3 FromA = Origin - A;
    const Vec3 Q = glm::cross(FromA, Edge1);
    return {
        .Along = glm::dot(Edge2, Q) / Determinant,
        .U = glm::dot(FromA, P) / Determinant,
        .V = glm::dot(Direction, Q) / Determinant,
        .Determinant = Determinant,
    };
}

[[nodiscard]] inline Quat ShortestArcRotation(const Vec3& FromUnit, const Vec3& ToUnit) noexcept {
    const f32 CosAngle = glm::dot(FromUnit, ToUnit);
    if (CosAngle <= -1.0f + 1e-6f) {
        Vec3 HalfTurnAxis = glm::cross(Axis::Right, FromUnit);
        if (glm::dot(HalfTurnAxis, HalfTurnAxis) < 1e-6f) {
            HalfTurnAxis = glm::cross(Axis::Up, FromUnit);
        }
        HalfTurnAxis = glm::normalize(HalfTurnAxis);
        return Quat{0.0f, HalfTurnAxis.x, HalfTurnAxis.y, HalfTurnAxis.z};
    }
    const Vec3 TurnAxis = glm::cross(FromUnit, ToUnit);
    return glm::normalize(Quat{1.0f + CosAngle, TurnAxis.x, TurnAxis.y, TurnAxis.z});
}

[[nodiscard]] inline Quat QuatFromPitchYawRollDeg(const Vec3& PitchYawRollDeg) noexcept {
    const Vec3 Radians = glm::radians(PitchYawRollDeg);
    return glm::angleAxis(Radians.y, Axis::Up) * glm::angleAxis(Radians.x, Axis::Right) *
        glm::angleAxis(Radians.z, -Axis::Forward);
}

[[nodiscard]] inline Vec3 PitchYawRollDegOf(const Quat& Rotation) noexcept {
    const glm::dmat3 M = glm::mat3_cast(glm::dquat(glm::normalize(Rotation)));
    const f64 SinPitch = std::clamp(-M[2][1], -1.0, 1.0);
    const f64 Pitch = std::asin(SinPitch);
    f64 Yaw = 0.0;
    f64 Roll = 0.0;
    if (std::abs(SinPitch) < 0.9999999) {
        Yaw = std::atan2(M[2][0], M[2][2]);
        Roll = std::atan2(M[0][1], M[1][1]);
    } else {
        Yaw = std::atan2(-M[0][2], M[0][0]);
    }
    return Vec3{glm::degrees(Pitch), glm::degrees(Yaw), glm::degrees(Roll)};
}

[[nodiscard]] inline Quat SlerpShortest(const Quat& A, const Quat& B, f32 Alpha) noexcept {
    const f32 Clamped = std::clamp(Alpha, 0.0f, 1.0f);
    const Quat SafeB = (glm::dot(A, B) < 0.0f) ? -B : B;
    return glm::normalize(glm::slerp(A, SafeB, Clamped));
}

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

// The matrix that scales, then rotates, then moves. Equal to translate * rotate * scale without the two products.
[[nodiscard]] inline Mat4 ComposeTransform(const Vec3& Translation, const Quat& Rotation, const Vec3& Scale) noexcept {
    Mat4 Matrix = glm::mat4_cast(Rotation);
    Matrix[0] *= Scale.x;
    Matrix[1] *= Scale.y;
    Matrix[2] *= Scale.z;
    Matrix[3] = Vec4{Translation, 1.0f};
    return Matrix;
}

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
