#pragma once

#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/particles/ParticleEffect.h"

namespace plana::particles {

inline constexpr f32 ParticleMaxRefractionStrength = 0.2f;

enum class ParticleStartModule : u8 {
    Lifetime,
    SpawnSphere,
    SpawnRing,
    ConeVelocity,
    Size,
    Color,
    Rotation,
};

enum class ParticleUpdateModule : u8 {
    Acceleration,
    Drag,
    Turbulence,
    Vortex,
    SizeOverLife,
    ColorOverLife,
    DepthCollision,
    Dissolve,
};

// The renderers whose "render" object may hold Key; empty for a key no renderer has.
[[nodiscard]] std::vector<ParticleRendererType> ListRenderersWithKey(std::string_view Key);

}  // namespace plana::particles
