#pragma once

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/particles/ParticleEffect.h"

namespace plana::core {

// A number, or {"random": [min, max]}.
template <>
struct FieldCodec<particles::ParticleRange> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const particles::ParticleRange& Value);
    [[nodiscard]] static Result<particles::ParticleRange> FromJson(const Json& Value);
    [[nodiscard]] static Json Schema();
};

// A linear RGBA color, or {"random": [color, color]}.
template <>
struct FieldCodec<particles::ParticleColorRange> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const particles::ParticleColorRange& Value);
    [[nodiscard]] static Result<particles::ParticleColorRange> FromJson(const Json& Value);
    [[nodiscard]] static Json Schema();
};

// A number, or {"over_life": [[life_fraction, value], ...]}.
template <>
struct FieldCodec<particles::ParticleCurve> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const particles::ParticleCurve& Value);
    [[nodiscard]] static Result<particles::ParticleCurve> FromJson(const Json& Value);
    [[nodiscard]] static Json Schema();
};

// A linear RGBA color, or {"gradient": [[life_fraction, color], ...]}.
template <>
struct FieldCodec<particles::ParticleGradient> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const particles::ParticleGradient& Value);
    [[nodiscard]] static Result<particles::ParticleGradient> FromJson(const Json& Value);
    [[nodiscard]] static Json Schema();
};

}  // namespace plana::core
