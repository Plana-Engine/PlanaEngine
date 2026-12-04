#include "plana/render/ReflectionProbePlan.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numeric>

namespace plana::render {

namespace {

[[nodiscard]] u64 MixHash(u64 Hash, u64 Value) noexcept {
    // hash_combine-style mix, then an FNV prime multiply.
    Hash ^= Value + 0x9E3779B97F4A7C15ULL + (Hash << 6u) + (Hash >> 2u);
    return Hash * 0x100000001B3ULL;
}

}  // namespace

std::vector<u32> OrderReflectionProbes(std::span<const RenderReflectionProbe> Probes) {
    std::vector<u32> Order(Probes.size());
    std::iota(Order.begin(), Order.end(), 0u);
    const auto Volume = [&](u32 Index) {
        const core::Vec3& Half = Probes[Index].HalfExtentsM;
        return Half.x * Half.y * Half.z;
    };
    std::ranges::stable_sort(Order, [&](u32 Lhs, u32 Rhs) {
        return Volume(Lhs) < Volume(Rhs);
    });
    if (Order.size() > MaxReflectionProbes) {
        Order.resize(MaxReflectionProbes);
    }
    return Order;
}

std::vector<u32> AssignReflectionProbeSlots(
    std::span<const RenderReflectionProbe> Probes,
    std::span<const u32> Order,
    std::span<u64> SlotEntityIds
) {
    // Free the slots of probes that are no longer used.
    for (u64& SlotEntity : SlotEntityIds) {
        const bool StillUsed = std::ranges::any_of(Order, [&](u32 ProbeIndex) {
            return Probes[ProbeIndex].EntityId == SlotEntity;
        });
        if (!StillUsed) {
            SlotEntity = 0;
        }
    }
    std::vector<u32> Slots(Order.size(), 0u);
    for (usize OrderIndex = 0; OrderIndex < Order.size(); ++OrderIndex) {
        const u64 EntityId = Probes[Order[OrderIndex]].EntityId;
        auto Found = std::ranges::find(SlotEntityIds, EntityId);
        if (EntityId == 0 || Found == SlotEntityIds.end()) {
            Found = std::ranges::find(SlotEntityIds, 0ULL);
        }
        if (Found == SlotEntityIds.end()) {
            // More probes than slots: Order is already capped at MaxReflectionProbes, so this only happens when the
            // caller passes fewer slots. Reuse the last slot.
            Found = SlotEntityIds.end() - 1;
        }
        *Found = (EntityId == 0) ? ~0ULL : EntityId;
        Slots[OrderIndex] = static_cast<u32>(Found - SlotEntityIds.begin());
    }
    return Slots;
}

u64 ComputeReflectionProbeCaptureKey(const RenderReflectionProbe& Probe, u64 ContentRevision) noexcept {
    u64 Hash = 0xCBF29CE484222325ULL;
    Hash = MixHash(Hash, std::bit_cast<u64>(Probe.WorldPosition.X));
    Hash = MixHash(Hash, std::bit_cast<u64>(Probe.WorldPosition.Y));
    Hash = MixHash(Hash, std::bit_cast<u64>(Probe.WorldPosition.Z));
    Hash = MixHash(Hash, Probe.RecaptureCounter);
    Hash = MixHash(Hash, ContentRevision);
    // 0 means "never captured" in the renderer.
    return (Hash == 0) ? 1ULL : Hash;
}

core::Mat4 BuildReflectionProbeFaceView(u32 Face, const core::Vec3& Eye) noexcept {
    static constexpr std::array<core::Vec3, ReflectionProbeFaceCount> Directions{
        core::Vec3{1.0f, 0.0f, 0.0f},
        core::Vec3{-1.0f, 0.0f, 0.0f},
        core::Vec3{0.0f, 1.0f, 0.0f},
        core::Vec3{0.0f, -1.0f, 0.0f},
        core::Vec3{0.0f, 0.0f, 1.0f},
        core::Vec3{0.0f, 0.0f, -1.0f},
    };
    const core::Vec3 Direction = Directions[std::min(Face, ReflectionProbeFaceCount - 1u)];
    const core::Vec3 Up = (std::abs(Direction.y) > 0.5f) ? core::Vec3{0.0f, 0.0f, 1.0f} : core::Vec3{0.0f, 1.0f, 0.0f};
    return glm::lookAtRH(Eye, Eye + Direction, Up);
}

}  // namespace plana::render
