#include "plana/render/DecalPlan.h"

#include <algorithm>
#include <numeric>

namespace plana::render {

std::vector<u32> PlanDecalDrawOrder(
    std::span<const RenderDecal> Decals,
    const core::WorldPosition64& Eye,
    u32 MaxDecals
) {
    std::vector<u32> Order(Decals.size());
    std::iota(Order.begin(), Order.end(), 0u);
    if (Order.size() > MaxDecals) {
        std::vector<f32> DistanceSquared(Decals.size());
        for (usize Index = 0; Index < Decals.size(); ++Index) {
            const core::Vec3 Offset = Decals[Index].WorldPosition.ToCameraRelative(Eye);
            DistanceSquared[Index] = glm::dot(Offset, Offset);
        }
        std::ranges::stable_sort(Order, [&DistanceSquared](u32 Left, u32 Right) {
            return DistanceSquared[Left] < DistanceSquared[Right];
        });
        Order.resize(MaxDecals);
        std::ranges::sort(Order);
    }
    std::ranges::stable_sort(Order, [Decals](u32 Left, u32 Right) {
        return Decals[Left].SortOrder < Decals[Right].SortOrder;
    });
    return Order;
}

}  // namespace plana::render
