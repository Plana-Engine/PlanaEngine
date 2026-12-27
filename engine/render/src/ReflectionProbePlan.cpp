#include "plana/render/ReflectionProbePlan.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numeric>
#include <utility>

namespace plana::render {

namespace {

[[nodiscard]] u64 MixHash(u64 Hash, u64 Value) noexcept {
    Hash ^= Value + 0x9E3779B97F4A7C15ULL + (Hash << 6u) + (Hash >> 2u);
    return Hash * 0x100000001B3ULL;
}

}  // namespace

std::vector<u32> OrderReflectionProbes(
    std::span<const RenderReflectionProbe> Probes,
    const core::WorldPosition64& CameraPosition
) {
    std::vector<u32> Order(Probes.size());
    std::ranges::iota(Order, 0u);
    const auto Volume = [&](u32 Index) {
        const core::Vec3& Half = Probes[Index].HalfExtentsM;
        return Half.x * Half.y * Half.z;
    };
    if (Order.size() > MaxReflectionProbes) {
        const auto DistanceToBox = [&](u32 Index) {
            const RenderReflectionProbe& Probe = Probes[Index];
            const core::Vec3 FromCenter = glm::abs(Probe.WorldPosition.ToCameraRelative(CameraPosition));
            return glm::length(glm::max(FromCenter - Probe.HalfExtentsM, core::Vec3{0.0f}));
        };
        std::ranges::stable_sort(Order, {}, [&](u32 Index) {
            return std::pair{DistanceToBox(Index), Volume(Index)};
        });
        Order.resize(MaxReflectionProbes);
        std::ranges::sort(Order);
    }
    std::ranges::stable_sort(Order, {}, Volume);
    return Order;
}

std::vector<u32> AssignReflectionProbeSlots(
    std::span<const RenderReflectionProbe> Probes,
    std::span<const u32> Order,
    std::span<u64> SlotEntityIds
) {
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
    Hash = MixHash(Hash, Probe.RecaptureSerial);
    Hash = MixHash(Hash, ContentRevision);
    return (Hash == 0) ? 1ULL : Hash;
}

core::Mat4 BuildCubeFaceView(u32 Face, const core::Vec3& Eye) noexcept {
    static constexpr std::array<core::Vec3, ReflectionProbeFaceCount> Directions{
        core::Axis::Right,
        -core::Axis::Right,
        core::Axis::Up,
        -core::Axis::Up,
        -core::Axis::Forward,
        core::Axis::Forward,
    };
    const core::Vec3 Direction = Directions[std::min(Face, ReflectionProbeFaceCount - 1u)];
    const core::Vec3 Up = (std::abs(Direction.y) > 0.5f) ? -core::Axis::Forward : core::Axis::Up;
    return glm::lookAtRH(Eye, Eye + Direction, Up);
}

}  // namespace plana::render
