#pragma once

#include <span>
#include <vector>

#include "plana/core/Types.h"

namespace plana::render {

inline constexpr u32 TransparentParticleRunMax = 4095u;

struct TransparentOrderItem {
    i32 SortPriority = 0;
    f32 CameraDistanceSquared = 0.0f;
    u64 TieKey = 0;
    bool ParticleEmitter = false;
    u32 Index = 0;
};

struct TransparentRun {
    bool ParticleEmitters = false;
    std::vector<u32> Indices;
};

[[nodiscard]] std::vector<TransparentRun> OrderTransparentRuns(std::span<const TransparentOrderItem> Items);

}  // namespace plana::render
