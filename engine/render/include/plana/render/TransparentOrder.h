#pragma once

#include <span>
#include <vector>

#include "plana/core/Types.h"

namespace plana::render {

// Most particle draw runs one frame can have: a run is the top 12 bits of the GPU particle sort key, and the last
// value stays free so no live key equals the unused one.
inline constexpr u32 TransparentParticleRunMax = 4095u;

// A transparent surface draw or a particle emitter, drawn after the fog apply pass.
struct TransparentOrderItem {
    // Higher draws later (over lower), whatever the distance.
    i32 SortPriority = 0;
    f32 CameraDistanceSquared = 0.0f;
    // Breaks distance ties so the order stays the same from frame to frame.
    u64 TieKey = 0;
    bool ParticleEmitter = false;
    // Index into the caller's surface draws or emitters.
    u32 Index = 0;
};

// One draw pass: surface draws in back-to-front order, or a group of emitters whose particles the GPU sorts
// together back to front.
struct TransparentRun {
    bool ParticleEmitters = false;
    std::vector<u32> Indices;
};

// Orders the items by SortPriority, then farthest first, and splits them into runs of one kind (an emitter run also
// keeps one SortPriority). With more than TransparentParticleRunMax emitter runs, every surface draws first and every
// emitter after them in one run.
[[nodiscard]] std::vector<TransparentRun> OrderTransparentRuns(std::span<const TransparentOrderItem> Items);

}  // namespace plana::render
