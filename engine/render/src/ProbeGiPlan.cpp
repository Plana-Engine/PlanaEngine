#include "plana/render/ProbeGiPlan.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "plana/render/ShaderInterop.h"

namespace plana::render {

GiVolumeLayout ComputeGiVolumeLayout(const core::Vec3& HalfExtentsM, f32 ProbeSpacingM) noexcept {
    GiVolumeLayout Layout{};
    const f32 Spacing = std::max(ProbeSpacingM, 0.01f);
    for (u32 Axis = 0; Axis < 3u; ++Axis) {
        const auto Index = static_cast<i32>(Axis);
        const f32 Size = std::max(HalfExtentsM[Index] * 2.0f, MinGiCellSizeM * 2.0f);
        const u32 Count = std::clamp(static_cast<u32>(std::round(Size / Spacing)), 2u, interop::GiMaxProbesPerAxis);
        const f32 CellSize = Size / static_cast<f32>(Count);
        Layout.ProbeCounts[Axis] = Count;
        Layout.ProbeSpacingM[Index] = CellSize;
        Layout.FirstProbeOffsetM[Index] = -0.5f * Size + 0.5f * CellSize;
    }
    return Layout;
}

std::vector<u32> SelectGiVolumes(std::span<const RenderGiVolume> Volumes) {
    std::vector<u32> Order(Volumes.size());
    std::ranges::iota(Order, 0u);
    const auto BoxVolume = [&](u32 Index) {
        const core::Vec3& Half = Volumes[Index].HalfExtentsM;
        return Half.x * Half.y * Half.z;
    };
    std::ranges::stable_sort(Order, [&](u32 Lhs, u32 Rhs) {
        return BoxVolume(Lhs) < BoxVolume(Rhs);
    });

    std::vector<u32> Selected;
    u32 TotalProbes = 0;
    for (const u32 Index : Order) {
        if (Selected.size() >= interop::GiMaxVolumes) {
            break;
        }
        const u32 Probes =
            ComputeGiVolumeLayout(Volumes[Index].HalfExtentsM, Volumes[Index].ProbeSpacingM).GetProbeCount();
        if (TotalProbes + Probes > interop::GiMaxProbes) {
            continue;
        }
        TotalProbes += Probes;
        Selected.push_back(Index);
    }
    return Selected;
}

u32 RoundGiRaysPerProbe(u32 RaysPerProbe) noexcept {
    const u32 Clamped = std::clamp(RaysPerProbe, interop::GiRayGroupSize, interop::GiMaxRaysPerProbe);
    return (Clamped + (interop::GiRayGroupSize / 2u)) / interop::GiRayGroupSize * interop::GiRayGroupSize;
}

GiProbeUpdateRange ScheduleGiProbeUpdates(u32 TotalProbes, u32 ProbesPerFrame, u64 FrameIndex) noexcept {
    if (TotalProbes == 0u || ProbesPerFrame == 0u) {
        return {};
    }
    const u32 Count = std::min(TotalProbes, ProbesPerFrame);
    return GiProbeUpdateRange{
        .FirstProbe = static_cast<u32>((FrameIndex * static_cast<u64>(Count)) % static_cast<u64>(TotalProbes)),
        .ProbeCount = Count,
    };
}

u32 CountGiSettleFrames(u32 TotalProbes, u32 ProbesPerFrame, f32 HistoryWeight) noexcept {
    if (TotalProbes == 0u || ProbesPerFrame == 0u) {
        return 0u;
    }
    // Old light also comes back from the walls: a probe gathers what surfaces reflect of the other probes' light.
    constexpr f32 MidGreyReflectance = 0.5f;
    const f32 Kept = 1.0f - ((1.0f - std::clamp(HistoryWeight, 0.0f, 0.99f)) * (1.0f - MidGreyReflectance));
    const f32 UpdatesPerProbe = std::ceil(std::log(0.01f) / std::log(Kept));
    const u32 FramesPerUpdate = (TotalProbes + ProbesPerFrame - 1u) / ProbesPerFrame;
    return static_cast<u32>(UpdatesPerProbe) * FramesPerUpdate;
}

}  // namespace plana::render
