#include "plana/render/TransparentOrder.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace plana::render {

namespace {

[[nodiscard]] f32 FiniteDistance(f32 DistanceSquared) noexcept {
    return std::isfinite(DistanceSquared) ? DistanceSquared : 0.0f;
}

[[nodiscard]] bool DrawsBefore(const TransparentOrderItem& Lhs, const TransparentOrderItem& Rhs) noexcept {
    if (Lhs.SortPriority != Rhs.SortPriority) {
        return Lhs.SortPriority < Rhs.SortPriority;
    }
    const f32 DistanceL = FiniteDistance(Lhs.CameraDistanceSquared);
    const f32 DistanceR = FiniteDistance(Rhs.CameraDistanceSquared);
    if (DistanceL != DistanceR) {
        return DistanceL > DistanceR;
    }
    if (Lhs.ParticleEmitter != Rhs.ParticleEmitter) {
        return !Lhs.ParticleEmitter;
    }
    if (Lhs.TieKey != Rhs.TieKey) {
        return Lhs.TieKey < Rhs.TieKey;
    }
    return Lhs.Index < Rhs.Index;
}

}  // namespace

std::vector<TransparentRun> OrderTransparentRuns(std::span<const TransparentOrderItem> Items) {
    std::vector<TransparentOrderItem> Ordered(Items.begin(), Items.end());
    std::ranges::sort(Ordered, DrawsBefore);

    std::vector<TransparentRun> Runs;
    u32 EmitterRunCount = 0;
    i32 RunPriority = 0;
    for (const TransparentOrderItem& Item : Ordered) {
        const bool SameRun = !Runs.empty() && Runs.back().ParticleEmitters == Item.ParticleEmitter &&
            (!Item.ParticleEmitter || RunPriority == Item.SortPriority);
        if (!SameRun) {
            Runs.push_back(TransparentRun{.ParticleEmitters = Item.ParticleEmitter, .Indices = {}});
            RunPriority = Item.SortPriority;
            EmitterRunCount += Item.ParticleEmitter ? 1u : 0u;
        }
        Runs.back().Indices.push_back(Item.Index);
    }
    if (EmitterRunCount <= TransparentParticleRunMax) {
        return Runs;
    }

    TransparentRun Surfaces{.ParticleEmitters = false, .Indices = {}};
    TransparentRun Emitters{.ParticleEmitters = true, .Indices = {}};
    for (const TransparentOrderItem& Item : Ordered) {
        (Item.ParticleEmitter ? Emitters : Surfaces).Indices.push_back(Item.Index);
    }
    Runs.clear();
    if (!Surfaces.Indices.empty()) {
        Runs.push_back(std::move(Surfaces));
    }
    Runs.push_back(std::move(Emitters));
    return Runs;
}

}  // namespace plana::render
